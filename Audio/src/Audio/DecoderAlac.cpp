// Apple Lossless (ALAC) in MP4/M4A, decoded with Apple's reference codec (Apache-2.0, fetched and statically linked, see
// sturdy_fetch_alac()). ALAC packets are independent, so a file is an index of packets with their first frame: seeking is a
// lookup plus one packet decode. The reference decoder trusts its input, so packets are copied into zero-padded buffers (it may
// read a few bytes past a truncated packet) and the build applies cmake/patches/alac-bounds-checks.patch for the frame lengths.

#include <Audio/Demux.hpp>

#if STURDY_AUDIO_ALAC
#include <ALACBitUtilities.h>
#include <ALACDecoder.h>
#endif

#include <Audio/Channels.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace SFT::Audio {

#if STURDY_AUDIO_ALAC
    namespace {
        constexpr u32 kMaxFrameLength = 65536;

        u32 be32(const u8 *p) { return (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]}; }

        struct ChannelMap {
            u32 wave_mask = 0;
            std::array<u8, 8> destination{}; // where ALAC channel i lands in WAVE order
        };

        // ALAC stores channels in Apple's layout order (C L R ..., see ALACAudioTypes.h); the engine's order for a layout
        // follows WAVE_FORMAT_EXTENSIBLE (FL FR FC LFE BL BR ...), so decoded channels are permuted into that.
        std::optional<ChannelMap> channel_map(u32 channels) {
            switch (channels) {
            case 1: return ChannelMap{0x4, {0}};
            case 2: return ChannelMap{0x3, {0, 1}};
            case 3: return ChannelMap{0x7, {2, 0, 1}};                  // C L R
            case 4: return ChannelMap{0x107, {2, 0, 1, 3}};             // C L R Cs
            case 5: return ChannelMap{0x37, {2, 0, 1, 3, 4}};           // C L R Ls Rs
            case 6: return ChannelMap{0x3F, {2, 0, 1, 4, 5, 3}};        // C L R Ls Rs LFE
            case 7: return ChannelMap{0x13F, {2, 0, 1, 4, 5, 6, 3}};    // C L R Ls Rs Cs LFE
            case 8: return ChannelMap{0xFF, {2, 6, 7, 0, 1, 4, 5, 3}};  // C Lc Rc L R Ls Rs LFE
            default: return std::nullopt;
            }
        }

        struct IndexedPacket {
            std::span<const std::byte> data;
            u64 first_frame = 0;
            u32 frames = 0;
        };

        class AlacStreamDecoder final : public StreamDecoder {
          public:
            static std::unique_ptr<AlacStreamDecoder> create(EncodedBytes bytes, std::unique_ptr<Demuxer> demuxer, const DemuxTrack &track) {
                const std::vector<u8> &cookie = track.codec_private;
                if (cookie.size() < sizeof(ALACSpecificConfig)) return nullptr;
                auto decoder = std::unique_ptr<AlacStreamDecoder>(new AlacStreamDecoder());
                if (decoder->codec_.Init(const_cast<u8 *>(cookie.data()), static_cast<u32>(cookie.size())) != 0) return nullptr;
                const ALACSpecificConfig &config = decoder->codec_.mConfig;
                const auto map = channel_map(config.numChannels);
                if (!map || config.sampleRate == 0) return nullptr;
                decoder->map_ = *map;
                decoder->frame_length_ = config.frameLength;
                decoder->bit_depth_ = config.bitDepth;
                decoder->bytes_ = std::move(bytes);
                decoder->demuxer_ = std::move(demuxer);

                AudioStreamInfo &info = decoder->info_;
                info.channels = config.numChannels;
                info.sample_rate = config.sampleRate;
                info.codec = UString{"alac"};
                info.layout = config.numChannels <= 2 ? ChannelLayoutInfo::guess(config.numChannels) : layout_from_wave_mask(map->wave_mask, config.numChannels);

                // Index every packet of the track up front (views into the file; the demuxer already holds the table).
                decoder->demuxer_->seek(0.0);
                u64 frame = 0;
                while (const auto packet = decoder->demuxer_->next(track.id)) {
                    if (packet->data.empty() || packet->data.size() > (u64{1} << 24)) continue;
                    const u32 frames = std::min<u32>(config.frameLength, static_cast<u32>(std::llround(packet->duration_seconds * config.sampleRate)));
                    if (frames == 0) continue;
                    decoder->packets_.push_back(IndexedPacket{packet->data, frame, frames});
                    frame += frames;
                }
                if (decoder->packets_.empty()) return nullptr;
                info.total_frames = frame;

                usize largest = 0;
                for (const IndexedPacket &packet : decoder->packets_) largest = std::max(largest, packet.data.size());
                decoder->padded_.assign(largest + static_cast<usize>(config.frameLength) * 8 + 64, 0);
                decoder->pcm_.assign(static_cast<usize>(config.frameLength) * config.numChannels * 4, 0);
                decoder->frames_.assign(static_cast<usize>(config.frameLength) * config.numChannels, 0.0f);
                return decoder;
            }

            [[nodiscard]] const AudioStreamInfo &info() const override { return info_; }
            [[nodiscard]] u64 position() const override { return position_; }

            bool seek(u64 frame) override {
                frame = std::min(frame, info_.total_frames);
                position_ = frame;
                loaded_ = static_cast<usize>(-1);
                return true;
            }

            u64 read(f32 *out, u64 frames) override {
                const u32 channels = info_.channels;
                u64 produced = 0;
                while (produced < frames && position_ < info_.total_frames) {
                    // The packet holding `position_` (the previous one when reading on, found again by search after a seek).
                    const usize index = packet_of(position_);
                    if (index != loaded_ && !load(index)) { position_ = info_.total_frames; break; }
                    const IndexedPacket &packet = packets_[index];
                    const u64 skip = position_ - packet.first_frame;
                    const u64 available = std::min<u64>(loaded_frames_, packet.frames) - std::min<u64>(skip, loaded_frames_);
                    if (available == 0) { position_ = packet.first_frame + packet.frames; continue; }
                    const u64 take = std::min(available, frames - produced);
                    std::memcpy(out + produced * channels, frames_.data() + skip * channels, take * channels * sizeof(f32));
                    produced += take;
                    position_ += take;
                }
                return produced;
            }

          private:
            AlacStreamDecoder() = default;

            [[nodiscard]] usize packet_of(u64 frame) const {
                const auto it = std::upper_bound(packets_.begin(), packets_.end(), frame, [](u64 value, const IndexedPacket &p) { return value < p.first_frame; });
                return it == packets_.begin() ? 0 : static_cast<usize>(it - packets_.begin()) - 1;
            }

            bool load(usize index) {
                const IndexedPacket &packet = packets_[index];
                const usize size = packet.data.size();
                std::memcpy(padded_.data(), packet.data.data(), size);
                std::memset(padded_.data() + size, 0, padded_.size() - size);
                BitBuffer bits;
                BitBufferInit(&bits, padded_.data(), static_cast<u32>(size));
                u32 decoded = 0;
                const u32 channels = info_.channels;
                if (codec_.Decode(&bits, pcm_.data(), frame_length_, channels, &decoded) != 0 || decoded > frame_length_) {
                    loaded_ = static_cast<usize>(-1);
                    return false;
                }
                convert(decoded);
                loaded_ = index;
                loaded_frames_ = decoded;
                return true;
            }

            // The decoder's interleaved integers (16-bit, 24-bit packed for 20/24, or 32-bit) to float in WAVE channel order.
            void convert(u32 decoded) {
                const u32 channels = info_.channels;
                for (u32 i = 0; i < decoded; ++i) {
                    for (u32 c = 0; c < channels; ++c) {
                        const usize n = static_cast<usize>(i) * channels + c;
                        f32 value;
                        switch (bit_depth_) {
                        case 16: {
                            i16 s;
                            std::memcpy(&s, pcm_.data() + n * 2, 2);
                            value = static_cast<f32>(s) * (1.0f / 32768.0f);
                            break;
                        }
                        case 32: {
                            i32 s;
                            std::memcpy(&s, pcm_.data() + n * 4, 4);
                            value = static_cast<f32>(static_cast<f64>(s) * (1.0 / 2147483648.0));
                            break;
                        }
                        default: {
                            const u8 *p = pcm_.data() + n * 3;
                            i32 s = static_cast<i32>((u32{p[0]} << 8) | (u32{p[1]} << 16) | (u32{p[2]} << 24)) >> 8;
                            value = static_cast<f32>(s) * (1.0f / 8388608.0f);
                            break;
                        }
                        }
                        frames_[static_cast<usize>(i) * channels + map_.destination[c]] = value;
                    }
                }
            }

            ALACDecoder codec_;
            ChannelMap map_;
            u32 frame_length_ = 0;
            u32 bit_depth_ = 16;
            EncodedBytes bytes_;
            std::unique_ptr<Demuxer> demuxer_;
            std::vector<IndexedPacket> packets_;
            std::vector<u8> padded_;
            std::vector<u8> pcm_;
            std::vector<f32> frames_;
            AudioStreamInfo info_;
            u64 position_ = 0;
            usize loaded_ = static_cast<usize>(-1);
            u32 loaded_frames_ = 0;
        };
    } // namespace

    std::unique_ptr<StreamDecoder> make_alac_decoder(EncodedBytes bytes, std::unique_ptr<Demuxer> demuxer, const DemuxTrack &track) {
        return AlacStreamDecoder::create(std::move(bytes), std::move(demuxer), track);
    }
#else
    std::unique_ptr<StreamDecoder> make_alac_decoder(EncodedBytes, std::unique_ptr<Demuxer>, const DemuxTrack &) { return nullptr; }
#endif

} // namespace SFT::Audio
