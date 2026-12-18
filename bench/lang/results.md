# C++ vs Rust capture-loop benchmark

Date: 2026-12-17 13:30  
CPU: 13th Gen Intel(R) Core(TM) i5-13420H  
GPU/display: NVIDIA GeForce RTX 4050 Laptop GPU @ 279 Hz; Intel(R) UHD Graphics @ 144 Hz  
Loop: Desktop Duplication (primary monitor) -> D3D11 VideoProcessor BGRA->NV12 1920x1080. 5 alternating runs x 20 s each, animated window updating every refresh.  
Toolchains: clang++ (llvm-mingw) -O2 static; rustc (gnullvm) opt-level 3 + LTO. Same LLVM backend and linker.

| | C++ | Rust |
|---|---|---|
| Captured FPS (avg) | 275 | 280 |
| CPU per frame, loop only (us) | 508.0 (runs 430.3-628.7) | 458.1 (runs 380.1-525.0) |
| CPU % of whole machine | 1.16% | 1.07% |
| Init CPU (device + duplication setup, ms) | 188 | 191 |
| Cold start to exit, wall (ms) | 220 | 220 |
| Peak working set (MB) | 47.4 | 47.7 |
| Private memory (MB) | 63.8 | 63.6 |
| Binary size (KB, static) | 505 | 411 |

Raw runs:
```
{"lang":"cpp","seconds":20,"src":"2560x1440","frames":5596,"timeouts":0,"init_cpu_ms":171.9,"loop_cpu_ms":2687.5,"peak_ws_kb":48540,"private_kb":65232}
{"lang":"rust","seconds":20,"src":"2560x1440","frames":5595,"timeouts":0,"init_cpu_ms":203.1,"loop_cpu_ms":2937.5,"peak_ws_kb":49572,"private_kb":65320}
{"lang":"rust","seconds":20,"src":"2560x1440","frames":5596,"timeouts":0,"init_cpu_ms":187.5,"loop_cpu_ms":2734.4,"peak_ws_kb":48724,"private_kb":65032}
{"lang":"cpp","seconds":20,"src":"2560x1440","frames":5269,"timeouts":0,"init_cpu_ms":187.5,"loop_cpu_ms":3312.5,"peak_ws_kb":48556,"private_kb":64936}
{"lang":"cpp","seconds":20,"src":"2560x1440","frames":5446,"timeouts":0,"init_cpu_ms":203.1,"loop_cpu_ms":2843.8,"peak_ws_kb":48608,"private_kb":64412}
{"lang":"rust","seconds":20,"src":"2560x1440","frames":5593,"timeouts":0,"init_cpu_ms":203.1,"loop_cpu_ms":2625.0,"peak_ws_kb":48644,"private_kb":64788}
{"lang":"rust","seconds":20,"src":"2560x1440","frames":5591,"timeouts":0,"init_cpu_ms":187.5,"loop_cpu_ms":2125.0,"peak_ws_kb":48672,"private_kb":64368}
{"lang":"cpp","seconds":20,"src":"2560x1440","frames":5592,"timeouts":0,"init_cpu_ms":187.5,"loop_cpu_ms":2406.2,"peak_ws_kb":48560,"private_kb":66012}
{"lang":"cpp","seconds":20,"src":"2560x1440","frames":5594,"timeouts":0,"init_cpu_ms":187.5,"loop_cpu_ms":2718.8,"peak_ws_kb":48608,"private_kb":65844}
{"lang":"rust","seconds":20,"src":"2560x1440","frames":5596,"timeouts":0,"init_cpu_ms":171.9,"loop_cpu_ms":2390.6,"peak_ws_kb":48680,"private_kb":66020}
```
