//! CPU shader targets: the same Slang compiled to machine code for this CPU and run in-process, and to C++ source.
//!
//! `HostCallable` needs a CPU back-end (`slang-llvm`, which the build puts beside the test binaries, or a system C++ compiler); without one the
//! JIT tests report that and pass, so a machine that cannot run them is visible rather than red.

use core::ffi::c_void;
use sturdy::shader_compiler::{compile, cpu_jit_backend, CompileOptions, CpuJit, HostModule, Source, Stage, TargetFormat};

const KERNEL: &str = r#"
RWStructuredBuffer<float4> outBuf;
StructuredBuffer<float2> positions;

[shader("compute")]
[numthreads(8, 1, 1)]
void kernel(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= 20) return;
    float2 p = positions[i];
    outBuf[i] = float4(p.x * 2.0, p.y + 1.0, sin(p.x), float(i));
}
"#;

/// Slang's CPU buffer layout: `StructuredBuffer<T>` / `RWStructuredBuffer<T>` are a pointer and an element count.
#[repr(C)]
struct Buffer {
    data: *mut f32,
    count: usize,
}

/// The global uniforms of `KERNEL`, in declaration order.
#[repr(C)]
struct Globals {
    out: Buffer,
    positions: Buffer,
}

/// `ComputeVaryingInput`: the range of thread groups to run.
#[repr(C)]
struct Varying {
    start_group: [u32; 3],
    end_group: [u32; 3],
}

type Kernel = unsafe extern "C" fn(*const Varying, *const c_void, *const Globals);

fn module() -> Option<HostModule> {
    if cpu_jit_backend() == CpuJit::None {
        eprintln!("no CPU shader back-end here (no slang-llvm beside the test binary and no C++ compiler): skipping");
        return None;
    }
    let options = CompileOptions::default().target(TargetFormat::HostCallable).entry("kernel", Stage::Compute);
    Some(HostModule::compile(&Source::text("cpu_kernel", KERNEL), &options, "kernel").unwrap_or_else(|e| panic!("{e}")))
}

#[test]
fn a_slang_kernel_runs_as_machine_code_in_process() {
    let Some(module) = module() else { return };
    let function = module.function("kernel").expect("the module exports `kernel`");
    // SAFETY: `kernel` has the signature Slang documents for CPU compute entry points; the buffers outlive the call.
    let kernel: Kernel = unsafe { core::mem::transmute(function) };

    let mut positions: Vec<f32> = (0..20).flat_map(|i| [i as f32 * 0.5, -(i as f32)]).collect();
    let mut out = vec![0.0f32; 20 * 4];
    let globals = Globals {
        out: Buffer { data: out.as_mut_ptr(), count: 20 },
        positions: Buffer { data: positions.as_mut_ptr(), count: 20 },
    };
    // 20 threads at 8 per group: three groups
    let varying = Varying { start_group: [0, 0, 0], end_group: [3, 1, 1] };
    unsafe { kernel(&varying, core::ptr::null(), &globals) };

    for i in 0..20 {
        let x = i as f32 * 0.5;
        let got = &out[i * 4..i * 4 + 4];
        let want = [x * 2.0, -(i as f32) + 1.0, x.sin(), i as f32];
        for k in 0..4 {
            assert!((got[k] - want[k]).abs() < 1e-5, "i={i} k={k}: {} vs {}", got[k], want[k]);
        }
    }
}

#[test]
fn the_module_can_be_called_from_several_threads_over_disjoint_ranges() {
    let Some(module) = module() else { return };
    let kernel: Kernel = unsafe { core::mem::transmute(module.function("kernel").unwrap()) };
    let mut positions: Vec<f32> = (0..20).flat_map(|i| [i as f32, 0.0]).collect();
    let mut out = vec![0.0f32; 20 * 4];
    let globals = Globals { out: Buffer { data: out.as_mut_ptr(), count: 20 }, positions: Buffer { data: positions.as_mut_ptr(), count: 20 } };
    struct Shared(*const Globals);
    unsafe impl Sync for Shared {}
    unsafe impl Send for Shared {}
    let shared = Shared(&globals);
    std::thread::scope(|s| {
        for g in 0..3u32 {
            let shared = &shared;
            s.spawn(move || {
                let varying = Varying { start_group: [g, 0, 0], end_group: [g + 1, 1, 1] };
                unsafe { kernel(&varying, core::ptr::null(), shared.0) };
            });
        }
    });
    assert!((0..20).all(|i| out[i * 4 + 3] == i as f32), "{:?}", out.iter().skip(3).step_by(4).collect::<Vec<_>>());
}

#[test]
fn missing_functions_and_bad_entries_are_reported() {
    let Some(module) = module() else { return };
    assert!(module.function("not_there").is_none());
    assert!(module.function("kernel_Group").is_some() && module.function("kernel_Thread").is_some(), "Slang exports the per-group and per-thread variants too");
    let options = CompileOptions::default().target(TargetFormat::HostCallable).entry("kernel", Stage::Compute);
    let e = HostModule::compile(&Source::text("x", KERNEL), &options, "nope").err().expect("no such entry point");
    assert!(e.0.contains("nope"), "{e}");
    let broken = HostModule::compile(&Source::text("bad", "[shader(\"compute\")][numthreads(1,1,1)] void kernel(uint3 i : SV_DispatchThreadID) { undefinedThing(); }"), &options, "kernel").err().expect("does not compile");
    assert!(broken.0.contains("undefinedThing"), "{broken}");
}

#[test]
fn cpp_source_is_available_without_any_back_end() {
    let options = CompileOptions::default().target(TargetFormat::CppSource).entry("kernel", Stage::Compute);
    let compiled = compile(&Source::text("cpp_kernel", KERNEL), &options).unwrap_or_else(|e| panic!("{e}"));
    let code = compiled.code_for("kernel", TargetFormat::CppSource).expect("C++ output");
    let text = String::from_utf8_lossy(&code.bytes);
    assert!(text.contains("kernel_Group") && text.contains("outBuf"), "{}", &text[..text.len().min(300)]);
}

#[test]
fn a_host_callable_target_has_no_bytes() {
    let options = CompileOptions::default().target(TargetFormat::HostCallable).entry("kernel", Stage::Compute);
    // the JIT may or may not be present: either way the bytes path must say how to get the code
    if let Ok(compiled) = compile(&Source::text("hc", KERNEL), &options) {
        assert!(compiled.code_for("kernel", TargetFormat::HostCallable).is_none());
    }
}
