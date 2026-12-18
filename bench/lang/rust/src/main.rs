// Rust side of the C++-vs-Rust test. Hot loop must stay identical to ../cpp/capbench.cpp.
use windows::core::Interface;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Direct3D::*;
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;
use windows::Win32::Graphics::Dxgi::*;
use windows::Win32::System::ProcessStatus::*;
use windows::Win32::System::SystemInformation::GetTickCount64;
use windows::Win32::System::Threading::*;
use windows::Win32::UI::HiDpi::*;

fn ms(f: FILETIME) -> f64 {
    (((f.dwHighDateTime as u64) << 32) | f.dwLowDateTime as u64) as f64 / 10000.0
}

fn main() -> windows::core::Result<()> {
    let seconds: u64 = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(30);
    unsafe {
        let _ = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        let fac: IDXGIFactory1 = CreateDXGIFactory1()?;
        let mut found: Option<(IDXGIAdapter1, IDXGIOutput)> = None;
        let mut i = 0;
        'outer: while let Ok(ad) = fac.EnumAdapters1(i) {
            let mut j = 0;
            while let Ok(o) = ad.EnumOutputs(j) {
                let d = o.GetDesc()?;
                if d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0 {
                    found = Some((ad.clone(), o));
                    break 'outer;
                }
                j += 1;
            }
            i += 1;
        }
        let (ad, out) = found.expect("no primary output");

        let mut dev = None;
        let mut ctx = None;
        D3D11CreateDevice(&ad, D3D_DRIVER_TYPE_UNKNOWN, HMODULE::default(),
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            None, D3D11_SDK_VERSION, Some(&mut dev), None, Some(&mut ctx))?;
        let dev: ID3D11Device = dev.unwrap();
        let ctx: ID3D11DeviceContext = ctx.unwrap();
        let o1: IDXGIOutput1 = out.cast()?;
        let dup = o1.DuplicateOutput(&dev)?;
        let dd = dup.GetDesc();
        let (w, h) = (dd.ModeDesc.Width, dd.ModeDesc.Height);

        let vdev: ID3D11VideoDevice = dev.cast()?;
        let vctx: ID3D11VideoContext = ctx.cast()?;
        let cd = D3D11_VIDEO_PROCESSOR_CONTENT_DESC {
            InputFrameFormat: D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
            InputFrameRate: DXGI_RATIONAL { Numerator: 60, Denominator: 1 },
            InputWidth: w, InputHeight: h,
            OutputFrameRate: DXGI_RATIONAL { Numerator: 60, Denominator: 1 },
            OutputWidth: 1920, OutputHeight: 1080,
            Usage: D3D11_VIDEO_USAGE_OPTIMAL_SPEED,
        };
        let ven = vdev.CreateVideoProcessorEnumerator(&cd)?;
        let vp = vdev.CreateVideoProcessor(&ven, 0)?;
        let td = D3D11_TEXTURE2D_DESC {
            Width: 1920, Height: 1080, MipLevels: 1, ArraySize: 1, Format: DXGI_FORMAT_NV12,
            SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 }, Usage: D3D11_USAGE_DEFAULT,
            BindFlags: D3D11_BIND_RENDER_TARGET.0 as u32, CPUAccessFlags: 0, MiscFlags: 0,
        };
        let mut nv12 = None;
        dev.CreateTexture2D(&td, None, Some(&mut nv12))?;
        let nv12 = nv12.unwrap();
        let ovd = D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC {
            ViewDimension: D3D11_VPOV_DIMENSION_TEXTURE2D,
            Anonymous: D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC_0 { Texture2D: D3D11_TEX2D_VPOV { MipSlice: 0 } },
        };
        let mut ov = None;
        vdev.CreateVideoProcessorOutputView(&nv12, &ven, &ovd, Some(&mut ov))?;
        let ov = ov.unwrap();

        let cpu_now = || {
            let (mut c, mut e, mut k, mut u) = Default::default();
            let _ = GetProcessTimes(GetCurrentProcess(), &mut c, &mut e, &mut k, &mut u);
            ms(k) + ms(u)
        };
        let init_cpu = cpu_now();
        let end = GetTickCount64() + seconds * 1000;
        let (mut frames, mut timeouts) = (0i64, 0i64);
        while GetTickCount64() < end {
            let mut fi = DXGI_OUTDUPL_FRAME_INFO::default();
            let mut res = None;
            match dup.AcquireNextFrame(100, &mut fi, &mut res) {
                Err(e) if e.code() == DXGI_ERROR_WAIT_TIMEOUT => { timeouts += 1; continue; }
                Err(e) => return Err(e),
                Ok(()) => {}
            }
            if fi.LastPresentTime != 0 {
                let tex: ID3D11Texture2D = res.unwrap().cast()?;
                let ivd = D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC {
                    FourCC: 0, ViewDimension: D3D11_VPIV_DIMENSION_TEXTURE2D,
                    Anonymous: D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC_0 { Texture2D: D3D11_TEX2D_VPIV { MipSlice: 0, ArraySlice: 0 } },
                };
                let mut iv = None;
                if vdev.CreateVideoProcessorInputView(&tex, &ven, &ivd, Some(&mut iv)).is_ok() {
                    let st = D3D11_VIDEO_PROCESSOR_STREAM {
                        Enable: TRUE,
                        pInputSurface: std::mem::ManuallyDrop::new(iv),
                        ..Default::default()
                    };
                    let streams = [st];
                    vctx.VideoProcessorBlt(&vp, &ov, 0, &streams)?;
                    let [mut st] = streams;
                    std::mem::ManuallyDrop::drop(&mut st.pInputSurface);
                    frames += 1;
                }
            }
            dup.ReleaseFrame()?;
        }
        ctx.Flush();

        let loop_cpu = cpu_now() - init_cpu;
        let mut pm = PROCESS_MEMORY_COUNTERS_EX::default();
        GetProcessMemoryInfo(GetCurrentProcess(), &mut pm as *mut _ as *mut PROCESS_MEMORY_COUNTERS,
            std::mem::size_of::<PROCESS_MEMORY_COUNTERS_EX>() as u32)?;
        println!("{{\"lang\":\"rust\",\"seconds\":{},\"src\":\"{}x{}\",\"frames\":{},\"timeouts\":{},\"init_cpu_ms\":{:.1},\"loop_cpu_ms\":{:.1},\"peak_ws_kb\":{},\"private_kb\":{}}}",
            seconds, w, h, frames, timeouts, init_cpu, loop_cpu, pm.PeakWorkingSetSize / 1024, pm.PrivateUsage / 1024);
    }
    Ok(())
}
