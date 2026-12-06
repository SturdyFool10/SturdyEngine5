// CPU-only check of the DXIL profile the renderer compiles for on a D3D12 driver: the highest shader model the driver reports, capped at the 6.6
// the renderer is written for and floored at 6.0, the first DXIL. Drivers that report nothing keep the 6.6 of old.

#include <Renderer/ShaderTarget.hpp>

#include <iostream>
#include <string_view>

namespace {

    int g_failures = 0;

    void expect(SFT::u32 shader_model, std::string_view profile) {
        const std::string_view actual = SFT::Renderer::dxil_profile_for_shader_model(shader_model);
        if (actual != profile) {
            std::cerr << "FAILED: shader model 0x" << std::hex << shader_model << std::dec << " gave " << actual << ", expected " << profile << '\n';
            ++g_failures;
        }
    }

} // namespace

int main() {
    expect(0x00, "sm_6_6"); // not reported
    expect(0x6B, "sm_6_10"); // newer than the renderer knows
    expect(0x6A, "sm_6_10");
    expect(0x69, "sm_6_9");
    expect(0x68, "sm_6_8");
    expect(0x67, "sm_6_7");
    expect(0x66, "sm_6_6");
    expect(0x65, "sm_6_5"); // the Intel HD 630 of the report that started this
    expect(0x64, "sm_6_4");
    expect(0x63, "sm_6_3");
    expect(0x62, "sm_6_2");
    expect(0x61, "sm_6_1");
    expect(0x60, "sm_6_0");
    expect(0x51, "sm_6_0"); // below DXIL: clamped; the adapter is skipped before this is ever asked
    // What is compiled is the driver's model, lowered to what the DXC in use can do (0: not known, lowers nothing).
    const auto effective = [](SFT::u32 driver, SFT::u32 compiler, SFT::u32 expected) {
        const SFT::u32 actual = SFT::Renderer::effective_dxil_shader_model(driver, compiler);
        if (actual != expected) {
            std::cerr << "FAILED: driver 0x" << std::hex << driver << " compiler 0x" << compiler << " gave 0x" << actual << ", expected 0x" << expected << std::dec << '\n';
            ++g_failures;
        }
    };
    effective(0x6A, 0x6A, 0x6A); // a driver and a DXC both at 6.10
    effective(0x6A, 0x66, 0x66); // an older DXC holds a new driver back
    effective(0x65, 0x6A, 0x65); // an old driver is not raised by a new DXC
    effective(0x6A, 0x00, 0x6A); // DXC not probed (not Windows): nothing lowered
    effective(0x00, 0x6A, 0x66); // driver not reported: the 6.6 of old
    effective(0x00, 0x00, 0x66);

    // Drivers below DXIL get Shader Model 5.1 bytecode; "not reported" and everything from 6.0 up stay on DXIL.
    const auto needs_dxbc = [](SFT::u32 model, bool expected) {
        if (SFT::Renderer::shader_model_needs_dxbc(model) != expected) {
            std::cerr << "FAILED: shader model 0x" << std::hex << model << std::dec << " DXBC expectation\n";
            ++g_failures;
        }
    };
    needs_dxbc(0x00, false);
    needs_dxbc(0x51, true);
    needs_dxbc(0x5F, true);
    needs_dxbc(0x60, false);
    needs_dxbc(0x66, false);
    return g_failures == 0 ? 0 : 1;
}
