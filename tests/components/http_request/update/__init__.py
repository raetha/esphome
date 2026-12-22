import esphome.codegen as cg
from tests.testing_helpers import ComponentManifestOverride


def override_manifest(manifest: ComponentManifestOverride) -> None:
    # setup() registers the entity as an OTA state listener, which the real to_code
    # requests through ota.request_ota_global_state_listener().
    async def to_code_testing(config):
        cg.add_define("USE_OTA_STATE_LISTENER")
        # Emitted by ota's final step, which the host build does not run
        # The ota, http_request.ota and http_request.update unit tests each register one
        cg.add_define("ESPHOME_OTA_GLOBAL_LISTENER_COUNT", 3)

    manifest.to_code = to_code_testing
