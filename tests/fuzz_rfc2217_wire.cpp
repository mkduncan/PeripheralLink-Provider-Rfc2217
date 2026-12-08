/*
 * Coverage-guided libFuzzer harness for PeripheralLink-Provider-Rfc2217.
 * Exercises WireParser (whole-buffer & 1-byte chunk splits), SimulatedRfc2217Server,
 * MinimalJsonObjectParser / parse_and_validate_config, and rfc2217_parse_uri.
 */

#include <cstddef>
#include <cstdint>

extern "C" void pl_rfc2217_fuzz_one_input(const uint8_t* data, size_t size);

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    pl_rfc2217_fuzz_one_input(data, size);
    return 0;
}
