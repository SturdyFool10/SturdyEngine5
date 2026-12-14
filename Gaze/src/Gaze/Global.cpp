#include <Gaze/Global.hpp>

namespace SFT::Gaze {

    namespace {

        struct Globals {
            Service service;
            std::shared_ptr<PushProvider> external;

            Globals() {
                Capabilities capabilities;
                capabilities.per_eye = true;
                capabilities.origin_3d = true;
                capabilities.screen_point = true;
                external = std::make_shared<PushProvider>("External", SourceKind::External, capabilities);
                (void)service.add_provider(external, external_priority);
            }
        };

        // Function-local static: constructed on first use, thread-safe, and never destroyed out from under a late caller during shutdown.
        Globals &globals() {
            static Globals *instance = new Globals();
            return *instance;
        }

    } // namespace

    Service &global_service() { return globals().service; }

    std::shared_ptr<PushProvider> external_provider() { return globals().external; }

} // namespace SFT::Gaze
