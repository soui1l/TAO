# TAO vs Medal - side-by-side run

- Date: 2026-12-17 17:00
- CPU: 13th Gen Intel(R) Core(TM) i5-13420H, 12 threads; RAM 32 GB
- GPUs: NVIDIA GeForce RTX 4050 Laptop GPU (2560x1440 @ 279 Hz); Intel(R) UHD Graphics (1920x1080 @ 144 Hz)
- Windows: Microsoft Windows 11 Home build 26300
- Game: TaoBenchGame, D3D11 borderless fullscreen on display 2, uncapped (tearing), GPU-bound (shader iterations 96)
- TAO: seconds=15 fps=60 width=1280 height=720 video_kbps=6300 codec=hevc system=1 mic=1
- Medal: skipped; recorder 2651.4511.1
- 45 s warm-up, then 2 rounds; each phase 30 s. Cost = vs mean of the baselines just before and after.

## Summary (mean over rounds)

| Recorder | Game FPS cost | 1% low cost | Stutters (base -> rec) | CPU % of machine | RAM private MB | Working set MB | GPU 3D % | GPU encoder % | Processes |
|---|---|---|---|---|---|---|---|---|---|
| TAO screen | 22.2% | 39.7% | 0.0 -> 0.0 | 1.26 | 198 | 191 | 1.80 | 0.00 | 1 |
| TAO game | 16.0% | 52.0% | 0.0 -> 0.0 | 1.65 | 206 | 200 | 6.25 | 0.00 | 1 |

## Every phase

| Phase | Round | Game FPS | 1% low | Max frame ms | Stutters | FPS cost | CPU % | Private MB | WS MB | GPU 3D % | GPU enc % | Procs | Valid |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | 0 | 147.8 | 140.1 | 7.7 | 0 | - | 0.00 | 0 | 0 | 0.00 | 0.00 | 0 | - |
| TAO screen | 1 | 113.9 | 82.2 | 13.3 | 0 | 22.9% | 1.32 | 198 | 191 | 1.73 | 0.00 | 1 | ok |
| baseline | 1 | 147.7 | 135.2 | 11.0 | 0 | - | 0.00 | 0 | 0 | 0.00 | 0.00 | 0 | - |
| TAO game | 1 | 124.3 | 65.1 | 16.9 | 0 | 15.9% | 1.69 | 206 | 199 | 6.14 | 0.00 | 1 | ok |
| baseline | 1 | 147.9 | 136.8 | 11.9 | 0 | - | 0.00 | 0 | 0 | 0.00 | 0.00 | 0 | - |
| TAO screen | 2 | 116.1 | 82.7 | 12.7 | 0 | 21.5% | 1.20 | 198 | 191 | 1.87 | 0.00 | 1 | ok |
| baseline | 2 | 147.7 | 135.4 | 8.7 | 0 | - | 0.00 | 0 | 0 | 0.00 | 0.00 | 0 | - |
| TAO game | 2 | 124.1 | 65.1 | 16.2 | 0 | 16.0% | 1.61 | 205 | 200 | 6.36 | 0.00 | 1 | ok |
| baseline | 2 | 147.9 | 134.9 | 12.1 | 0 | - | 0.00 | 0 | 0 | 0.00 | 0.00 | 0 | - |

TAO self-reports (a TAO game row only counts if its report says source game):
- bench-tao-game-1: `{"seconds":42.0,"frames":2494,"dropped":26,"cpu_ms":8187.5,"cpu_pct_machine":1.624,"working_set_mb":201.4,"peak_working_set_mb":201.4,"private_mb":208.3,"ring_mb":13.6,"encoder":"Intel® Hardware H265 Encoder MFT","source":"game","game_frames":2513,"late":0,"busy":26}`
- bench-tao-game-2: `{"seconds":42.0,"frames":2490,"dropped":31,"cpu_ms":7937.5,"cpu_pct_machine":1.574,"working_set_mb":202.6,"peak_working_set_mb":202.6,"private_mb":207.6,"ring_mb":13.6,"encoder":"Intel® Hardware H265 Encoder MFT","source":"game","game_frames":2509,"late":0,"busy":31}`
- bench-tao-screen-1: `{"seconds":42.0,"frames":1703,"dropped":818,"cpu_ms":6546.9,"cpu_pct_machine":1.299,"working_set_mb":192.0,"peak_working_set_mb":192.0,"private_mb":199.4,"ring_mb":9.1,"encoder":"Intel® Hardware H265 Encoder MFT","source":"screen","game_frames":0,"late":0,"busy":818}`
- bench-tao-screen-2: `{"seconds":42.0,"frames":1801,"dropped":720,"cpu_ms":6000.0,"cpu_pct_machine":1.190,"working_set_mb":192.9,"peak_working_set_mb":192.9,"private_mb":200.0,"ring_mb":9.1,"encoder":"Intel® Hardware H265 Encoder MFT","source":"screen","game_frames":0,"late":0,"busy":720}`
