# Frelio VapourSynth Filter

This branch maintains the x64 VapourSynth DirectShow filter used by Frelio, based on [AviSynth Filter](https://github.com/CrendKing/avisynth_filter/tree/a07ccda967261832233185f1e1d9979ba12593c0). Keep the original license and third-party notices.

The filter has its own COM identity and INI path. It passes format probing, color metadata and downstream information to the script. It supports paired registration and negotiates GPU delivery with Frelio Video Renderer. An incompatible downstream, interposed filter or unsupported sample must still work via ordinary delivery.

Keep vapoursynth_filter/src/SurfaceAbi.h byte-identical to Source/SurfaceAbi.h in Frelio-VideoRenderer. For a breaking change update SurfaceAbiVersion and the IInput IID in both projects, then update the bridge, script and lock in Frelio. Terminal.h owns the sample interface. Keep optional observer code out of production builds.

Place both projects beside Frelio. From Frelio run `./tools/Build-DirectShow.ps1` in PowerShell 7. Use `-Observer` for measurement only. The build does not register filters. The matching source archive includes its own offline Rebuild.ps1.
