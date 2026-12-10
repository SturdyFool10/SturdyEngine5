// Apple Lossless encoding in-house: Apple's reference encoder (the same statically linked, Apache-2.0 codec the decoder uses) producing packets, and a
// small MP4 writer around them. Written on every platform; the OS encoders (AudioToolbox) replace it where they exist.
//
// File layout: ftyp, mdat (the packets, streamed to disk as they are made so a long recording needs no memory), then moov (sample tables, the ALAC
// cookie, tags). mdat is limited to 4 GB (32-bit chunk offsets); beyond that use FLAC or WAV.

#include <Audio/AlacChannels.hpp>
#include <Audio/EncodeCommon.hpp>

#if STURDY_AUDIO_ALAC
#include <ALACAudioTypes.h>
#include <ALACEncoder.h>
#endif

namespace SFT::Audio {

#if STURDY_AUDIO_ALAC

    namespace {

        using Bytes = std::vector<u8>;

        void put_u8(Bytes &out, u32 v) { out.push_back(static_cast<u8>(v)); }
        void put_u16(Bytes &out, u32 v) {
            put_u8(out, v >> 8);
            put_u8(out, v);
        }
        void put_u32(Bytes &out, u32 v) {
            put_u16(out, v >> 16);
            put_u16(out, v & 0xFFFF);
        }
        void put_bytes(Bytes &out, const Bytes &more) { out.insert(out.end(), more.begin(), more.end()); }
        void put_fourcc(Bytes &out, const char *tag) {
            for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(tag[i]));
        }
        void put_zeros(Bytes &out, usize n) { out.insert(out.end(), n, 0); }

        /// An ISO base media box: size, type, payload.
        Bytes make_box(const char *type, const Bytes &payload) {
            Bytes box;
            put_u32(box, static_cast<u32>(payload.size() + 8));
            put_fourcc(box, type);
            put_bytes(box, payload);
            return box;
        }
        /// A full box: version and flags first.
        Bytes make_full_box(const char *type, u32 version_and_flags, const Bytes &payload) {
            Bytes body;
            put_u32(body, version_and_flags);
            put_bytes(body, payload);
            return make_box(type, body);
        }

        /// iTunes-style metadata item: a box named `type` holding one UTF-8 'data' box.
        Bytes make_tag_item(const char *type, std::string_view text) {
            Bytes data;
            put_u32(data, 1); // UTF-8
            put_u32(data, 0); // locale
            data.insert(data.end(), text.begin(), text.end());
            return make_box(type, make_box("data", data));
        }

        class AlacEncoder final : public detail::EncoderBase {
          public:
            explicit AlacEncoder(const EncoderConfig &config) : config_(config) {}

            [[nodiscard]] std::expected<void, UString> start() {
                const auto map = detail::alac_channel_map(config_.channels);
                if (!map) return std::unexpected("audio: ALAC carries 1 to 8 channels");
                map_ = *map;
                switch (config_.options.sample_format) {
                    case SampleFormat::Int32: bits_ = 32; format_ = SampleFormat::Int32; break;
                    case SampleFormat::Int16:
                    case SampleFormat::UInt8: bits_ = 16; format_ = SampleFormat::Int16; break;
                    default: bits_ = 24; format_ = SampleFormat::Int24; break;
                }
                packer_ = std::make_unique<detail::PcmPacker>(format_, false, config_.options.dither);
                codec_ = std::make_unique<ALACEncoder>();
                codec_->SetFrameSize(frame_size_);
                const u32 bytes = bits_ / 8;
                in_ = {};
                in_.mSampleRate = config_.sample_rate;
                in_.mFormatID = kALACFormatLinearPCM;
                in_.mFormatFlags = 12; // signed integer, packed
                in_.mBytesPerPacket = bytes * config_.channels;
                in_.mFramesPerPacket = 1;
                in_.mBytesPerFrame = in_.mBytesPerPacket;
                in_.mChannelsPerFrame = config_.channels;
                in_.mBitsPerChannel = bits_;
                out_ = {};
                out_.mSampleRate = config_.sample_rate;
                out_.mFormatID = kALACCodecFormat;
                out_.mFormatFlags = bits_ == 16 ? 1 : (bits_ == 24 ? 3 : 4);
                out_.mFramesPerPacket = frame_size_;
                out_.mChannelsPerFrame = config_.channels;
                if (codec_->InitializeEncoder(out_) != 0) return std::unexpected("audio: the ALAC encoder rejected the settings");
                cookie_.assign(codec_->GetMagicCookieSize(config_.channels), 0);
                u32 cookie_size = static_cast<u32>(cookie_.size());
                codec_->GetMagicCookie(cookie_.data(), &cookie_size);
                if (cookie_size == 0) return std::unexpected("audio: the ALAC encoder produced no setup data");
                cookie_.resize(cookie_size);
                packet_.assign(static_cast<usize>(frame_size_) * config_.channels * 4 + 1024, 0);

                auto writer = Foundation::Io::FileWriter::create(config_.path);
                if (!writer) return std::unexpected(io_error(writer.error()));
                writer_ = std::move(*writer);
                // ftyp, then the mdat header (its size is patched at the end), then packets.
                Bytes ftyp;
                put_fourcc(ftyp, "M4A ");
                put_u32(ftyp, 0);
                put_fourcc(ftyp, "M4A ");
                put_fourcc(ftyp, "mp42");
                put_fourcc(ftyp, "isom");
                put_zeros(ftyp, 4);
                const Bytes header = make_box("ftyp", ftyp);
                writer_.write(header.data(), header.size());
                mdat_header_at_ = writer_.tell();
                Bytes mdat;
                put_u32(mdat, 0);
                put_fourcc(mdat, "mdat");
                writer_.write(mdat.data(), mdat.size());
                payload_start_ = writer_.tell();
                if (!writer_.ok()) return std::unexpected(io_error(writer_.error()));
                return {};
            }

            bool write(const f32 *interleaved, usize frames) override {
                if (!error_.empty()) return false;
                pending_.insert(pending_.end(), interleaved, interleaved + frames * config_.channels);
                const usize per_packet = static_cast<usize>(frame_size_) * config_.channels;
                usize used = 0;
                while (pending_.size() - used >= per_packet) {
                    if (!encode_packet(pending_.data() + used, frame_size_)) return false;
                    used += per_packet;
                }
                pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(used));
                frames_ += frames;
                return error_.empty();
            }

            std::expected<void, UString> finish() override {
                if (!error_.empty()) return std::unexpected(error_);
                const u32 left = static_cast<u32>(pending_.size() / config_.channels);
                if (left > 0 && !encode_packet(pending_.data(), left)) return std::unexpected(error_);
                pending_.clear();
                const u64 payload = writer_.tell() - payload_start_;
                if (payload + 8 > 0xFFFFFFFFull) return std::unexpected("audio: ALAC in M4A is limited to 4 GB here; use FLAC or WAV for longer recordings");
                if (frames_in_packets_ == 0) return std::unexpected("audio: nothing was written");
                const Bytes moov = build_moov();
                if (!writer_.write(moov.data(), moov.size())) return std::unexpected(io_error(writer_.error()));
                // Patch the mdat size, then close.
                const u64 end = writer_.tell();
                if (!writer_.seek(mdat_header_at_)) return std::unexpected(io_error(writer_.error()));
                Bytes size;
                put_u32(size, static_cast<u32>(payload + 8));
                writer_.write(size.data(), size.size());
                if (!writer_.seek(end)) return std::unexpected(io_error(writer_.error()));
                return writer_.commit().transform_error([](const std::string &e) { return io_error(e); });
            }

          private:
            /// One packet of `frames` frames starting at `interleaved` (engine channel order, float).
            bool encode_packet(const f32 *interleaved, u32 frames) {
                const u32 channels = config_.channels;
                // Into ALAC's channel order, then to integers.
                reordered_.resize(static_cast<usize>(frames) * channels);
                for (u32 f = 0; f < frames; ++f) {
                    for (u32 c = 0; c < channels; ++c) reordered_[static_cast<usize>(f) * channels + c] = interleaved[static_cast<usize>(f) * channels + map_.destination[c]];
                }
                pcm_.clear();
                packer_->pack(reordered_.data(), reordered_.size(), pcm_);
                i32 size = static_cast<i32>(pcm_.size());
                if (codec_->Encode(in_, out_, reinterpret_cast<unsigned char *>(pcm_.data()), packet_.data(), &size) != 0 || size <= 0) return fail("audio: the ALAC encoder failed");
                if (!writer_.write(packet_.data(), static_cast<usize>(size))) return fail(io_error(writer_.error()));
                sizes_.push_back(static_cast<u32>(size));
                frames_in_packets_ += frames;
                last_packet_frames_ = frames;
                return true;
            }

            [[nodiscard]] Bytes build_moov() const {
                const u32 rate = config_.sample_rate;
                const u32 frames = static_cast<u32>(std::min<u64>(frames_in_packets_, 0xFFFFFFFFull));
                const u32 packet_count = static_cast<u32>(sizes_.size());

                Bytes mvhd;
                put_u32(mvhd, 0), put_u32(mvhd, 0); // creation, modification
                put_u32(mvhd, rate);
                put_u32(mvhd, frames);
                put_u32(mvhd, 0x00010000); // rate 1.0
                put_u16(mvhd, 0x0100);     // volume 1.0
                put_zeros(mvhd, 10);
                for (const u32 m : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u}) put_u32(mvhd, m);
                put_zeros(mvhd, 24);
                put_u32(mvhd, 2); // next track id

                Bytes tkhd;
                put_u32(tkhd, 0), put_u32(tkhd, 0);
                put_u32(tkhd, 1); // track id
                put_u32(tkhd, 0);
                put_u32(tkhd, frames);
                put_zeros(tkhd, 8);
                put_u16(tkhd, 0), put_u16(tkhd, 0);
                put_u16(tkhd, 0x0100);
                put_u16(tkhd, 0);
                for (const u32 m : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u}) put_u32(tkhd, m);
                put_u32(tkhd, 0), put_u32(tkhd, 0); // width, height

                Bytes mdhd;
                put_u32(mdhd, 0), put_u32(mdhd, 0);
                put_u32(mdhd, rate);
                put_u32(mdhd, frames);
                put_u16(mdhd, 0x55C4); // "und"
                put_u16(mdhd, 0);

                Bytes hdlr;
                put_u32(hdlr, 0);
                put_fourcc(hdlr, "soun");
                put_zeros(hdlr, 12);
                const char *name = "SoundHandler";
                hdlr.insert(hdlr.end(), name, name + std::strlen(name) + 1);

                Bytes smhd;
                put_u16(smhd, 0), put_u16(smhd, 0);

                Bytes url;
                const Bytes dref = make_full_box("dref", 0, [&] {
                    Bytes b;
                    put_u32(b, 1);
                    put_bytes(b, make_full_box("url ", 1, {}));
                    return b;
                }());
                const Bytes dinf = make_box("dinf", dref);

                // The sample entry: 'alac' wrapping the 'alac' box that carries the cookie.
                Bytes entry;
                put_zeros(entry, 6);
                put_u16(entry, 1);          // data reference
                put_u16(entry, 0), put_u16(entry, 0), put_u32(entry, 0); // version, revision, vendor
                put_u16(entry, config_.channels);
                put_u16(entry, bits_);
                put_u16(entry, 0), put_u16(entry, 0);
                put_u16(entry, rate <= 0xFFFF ? rate : 0), put_u16(entry, 0); // 16.16 sample rate; larger rates live in the cookie only
                put_bytes(entry, make_full_box("alac", 0, cookie_));
                Bytes stsd_payload;
                put_u32(stsd_payload, 1);
                put_bytes(stsd_payload, make_box("alac", entry));
                const Bytes stsd = make_full_box("stsd", 0, stsd_payload);

                // Every packet is `frame_size_` frames except possibly the last.
                Bytes stts_payload;
                const u32 full = last_packet_frames_ == frame_size_ ? packet_count : packet_count - 1;
                const u32 entries = (full > 0 ? 1u : 0u) + (full < packet_count ? 1u : 0u);
                put_u32(stts_payload, entries);
                if (full > 0) {
                    put_u32(stts_payload, full);
                    put_u32(stts_payload, frame_size_);
                }
                if (full < packet_count) {
                    put_u32(stts_payload, 1);
                    put_u32(stts_payload, last_packet_frames_);
                }
                const Bytes stts = make_full_box("stts", 0, stts_payload);

                Bytes stsc_payload;
                put_u32(stsc_payload, 1);
                put_u32(stsc_payload, 1);            // first chunk
                put_u32(stsc_payload, packet_count); // all packets in one chunk
                put_u32(stsc_payload, 1);
                const Bytes stsc = make_full_box("stsc", 0, stsc_payload);

                Bytes stsz_payload;
                put_u32(stsz_payload, 0);
                put_u32(stsz_payload, packet_count);
                for (const u32 s : sizes_) put_u32(stsz_payload, s);
                const Bytes stsz = make_full_box("stsz", 0, stsz_payload);

                Bytes stco_payload;
                put_u32(stco_payload, 1);
                put_u32(stco_payload, static_cast<u32>(payload_start_));
                const Bytes stco = make_full_box("stco", 0, stco_payload);

                Bytes stbl;
                for (const Bytes *part : {&stsd, &stts, &stsc, &stsz, &stco}) put_bytes(stbl, *part);
                Bytes minf;
                put_bytes(minf, make_full_box("smhd", 0, smhd));
                put_bytes(minf, dinf);
                put_bytes(minf, make_box("stbl", stbl));
                Bytes mdia;
                put_bytes(mdia, make_full_box("mdhd", 0, mdhd));
                put_bytes(mdia, make_full_box("hdlr", 0, hdlr));
                put_bytes(mdia, make_box("minf", minf));
                Bytes trak;
                put_bytes(trak, make_full_box("tkhd", 7, tkhd)); // enabled, in movie, in preview
                put_bytes(trak, make_box("mdia", mdia));
                Bytes moov;
                put_bytes(moov, make_full_box("mvhd", 0, mvhd));
                put_bytes(moov, make_box("trak", trak));
                if (const Bytes tags = build_tags(); !tags.empty()) put_bytes(moov, tags);
                return make_box("moov", moov);
            }

            [[nodiscard]] Bytes build_tags() const {
                Bytes ilst;
                for (const auto &[key, value] : config_.options.tags) {
                    const std::string_view k = key.cpp_string_view(), v = value.cpp_string_view();
                    const char *type = nullptr;
                    if (k == "title") type = "\xA9" "nam";
                    else if (k == "artist") type = "\xA9" "ART";
                    else if (k == "album") type = "\xA9" "alb";
                    else if (k == "comment") type = "\xA9" "cmt";
                    else if (k == "date") type = "\xA9" "day";
                    else if (k == "genre") type = "\xA9" "gen";
                    if (type != nullptr) put_bytes(ilst, make_tag_item(type, v));
                }
                if (ilst.empty()) return {};
                Bytes handler;
                put_u32(handler, 0);
                put_fourcc(handler, "mdir");
                put_fourcc(handler, "appl");
                put_zeros(handler, 9);
                Bytes meta;
                put_bytes(meta, make_full_box("hdlr", 0, handler));
                put_bytes(meta, make_box("ilst", ilst));
                return make_box("udta", make_full_box("meta", 0, meta));
            }

            EncoderConfig config_;
            Foundation::Io::FileWriter writer_;
            std::unique_ptr<ALACEncoder> codec_;
            std::unique_ptr<detail::PcmPacker> packer_;
            AudioFormatDescription in_{}, out_{};
            detail::AlacChannelMap map_;
            SampleFormat format_ = SampleFormat::Int16;
            u32 bits_ = 16;
            u32 frame_size_ = 4096;
            Bytes cookie_;
            std::vector<unsigned char> packet_;
            std::vector<f32> pending_, reordered_;
            std::vector<std::byte> pcm_;
            std::vector<u32> sizes_;
            u64 frames_in_packets_ = 0;
            u32 last_packet_frames_ = 0;
            u64 mdat_header_at_ = 0, payload_start_ = 0;
        };

        class AlacBackend final : public EncoderBackend {
          public:
            [[nodiscard]] ustr name() const override { return "ALAC (Apple reference encoder)"_ustr; }
            [[nodiscard]] AudioFormat format() const override { return AudioFormat::Alac; }
            [[nodiscard]] u32 max_channels() const override { return 8; }
            [[nodiscard]] u32 constrain_sample_rate(u32 requested) const override { return std::clamp(requested, 8000u, 384000u); }
            [[nodiscard]] std::expected<std::unique_ptr<AudioEncoder>, UString> open(const EncoderConfig &config) const override {
                auto encoder = std::make_unique<AlacEncoder>(config);
                if (auto started = encoder->start(); !started) return std::unexpected(started.error());
                return std::unique_ptr<AudioEncoder>(std::move(encoder));
            }
        };

    } // namespace

    std::unique_ptr<EncoderBackend> make_alac_encoder() { return std::make_unique<AlacBackend>(); }

#else

    std::unique_ptr<EncoderBackend> make_alac_encoder() { return nullptr; }

#endif

} // namespace SFT::Audio
