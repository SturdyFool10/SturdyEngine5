#include <XR/Futures.hpp>

namespace SFT::XR {

    Expected<Futures> Futures::create(const Instance &instance) {
        if (!instance.features().future) {
            return fail(ErrorKind::Unsupported, "XR_EXT_future is not enabled");
        }
        Futures futures;
        futures.poll_ = instance.function<PFN_xrPollFutureEXT>("xrPollFutureEXT");
        futures.cancel_ = instance.function<PFN_xrCancelFutureEXT>("xrCancelFutureEXT");
        if (futures.poll_ == nullptr || futures.cancel_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_EXT_future but does not provide xrPollFutureEXT / xrCancelFutureEXT");
        }
        futures.api_ = &instance.api();
        futures.instance_ = instance.handle();
        return futures;
    }

    Expected<FutureState> Futures::poll(XrFutureEXT future) const {
        XrFuturePollInfoEXT info{XR_TYPE_FUTURE_POLL_INFO_EXT};
        info.future = future;
        XrFuturePollResultEXT result{XR_TYPE_FUTURE_POLL_RESULT_EXT};
        if (const XrResult status = poll_(instance_, &info, &result); XR_FAILED(status)) {
            return std::unexpected(runtime_error(*api_, instance_, status, "xrPollFutureEXT"));
        }
        return result.state == XR_FUTURE_STATE_READY_EXT ? FutureState::Ready : FutureState::Pending;
    }

    Expected<void> Futures::cancel(XrFutureEXT future) const {
        XrFutureCancelInfoEXT info{XR_TYPE_FUTURE_CANCEL_INFO_EXT};
        info.future = future;
        if (const XrResult status = cancel_(instance_, &info); XR_FAILED(status)) {
            return std::unexpected(runtime_error(*api_, instance_, status, "xrCancelFutureEXT"));
        }
        return {};
    }

} // namespace SFT::XR
