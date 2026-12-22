import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.types import ConfigType
from tests.testing_helpers import ComponentManifestOverride


def override_manifest(manifest: ComponentManifestOverride) -> None:
    async def to_code_testing(config: ConfigType) -> None:
        # The real to_code sets it through ota.enable_deflate()
        cg.add_define("USE_OTA_DEFLATE")

    # The real schema rejects the host target by framework version; the update platform's
    # unit tests only need this platform's sources on the host.
    manifest.config_schema = cv.Schema({}, extra=cv.ALLOW_EXTRA)
    manifest.to_code = to_code_testing
