# Builds the chatbot with MSYS2 UCRT64 g++. Executables go to bin/, Dear ImGui objects to build/.
#   bin/agent_gui.exe  window front end (src/gui/gui_main.cpp)
#   bin/agent.exe      console front end (src/cli/cli_main.cpp)
#   bin/restore_config.exe  writes the default config back when it is broken (src/tools/restore_config.cpp)
#   bin/endocrine_sim.exe   plays the agent's hormones through scenarios, to tune them (src/tools/endocrine_sim.cpp)
#   bin/avatar_render.exe   draws an agent's avatar (data\avatar\<agent>\) to a .bmp, or lists its model's parts (src/tools/avatar_render.cpp)
# Usage: .\build.ps1          build both
#        .\build.ps1 -Clean   recompile Dear ImGui too
param([switch]$Clean)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$imgui = 'third_party/imgui'
# -Isrc: project headers are included by their folder, e.g. "agent/ChatAgent.hpp".
$common = @('-std=c++17', '-O2', '-Isrc', "-I$imgui", "-I$imgui/backends")
# -static: the exes run without MSYS2's libstdc++/libgcc DLLs on PATH (e.g. double-clicked from Explorer).
$link = @('-static', '-lwinhttp')

if ($Clean -and (Test-Path build)) { Remove-Item -Recurse -Force build }
New-Item -ItemType Directory -Force build, bin | Out-Null

# Dear ImGui changes rarely: compile each source once and reuse the object until the source changes.
$imguiSources = @(
    "$imgui/imgui.cpp", "$imgui/imgui_draw.cpp", "$imgui/imgui_tables.cpp", "$imgui/imgui_widgets.cpp",
    "$imgui/backends/imgui_impl_win32.cpp", "$imgui/backends/imgui_impl_dx11.cpp",
    "$imgui/misc/cpp/imgui_stdlib.cpp"
)
$objects = foreach ($src in $imguiSources) {
    $obj = "build/" + [IO.Path]::GetFileNameWithoutExtension($src) + ".o"
    if (-not (Test-Path $obj) -or (Get-Item $src).LastWriteTime -gt (Get-Item $obj).LastWriteTime) {
        Write-Host "compiling $src"
        & g++ @common -c $src -o $obj
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    $obj
}

<#
 # Compiles each job whose object is missing or older than its source, as many at a time as there are
 # processors: whisper.cpp's sources are big, and -O3 takes a while on each. Stops the build at the first that
 # fails, with what the compiler said (kept in the object's .log meanwhile, not shown when it works: upstream
 # code warns a lot).
 # A job: @{ src; obj; cc (gcc or g++); flags; deps (more files whose change recompiles it) }.
 #>
function Invoke-Compile($jobs) {
    $stale = @(foreach ($job in $jobs) {
        $built = if (Test-Path $job.obj) { (Get-Item $job.obj).LastWriteTime }
        if (-not $built -or @(@($job.src) + @($job.deps) | Where-Object { $_ -and (Get-Item $_).LastWriteTime -gt $built }).Count) {
            $job
        }
    })
    $pending = New-Object System.Collections.Queue
    $stale | ForEach-Object { $pending.Enqueue($_) }
    $running = @()
    while ($pending.Count -or $running.Count) {
        while ($pending.Count -and $running.Count -lt [int]$env:NUMBER_OF_PROCESSORS) {
            $job = $pending.Dequeue()
            Write-Host "compiling $($job.src)"
            $job.log  = "$($job.obj).log"
            $job.proc = Start-Process $job.cc -ArgumentList ($job.flags + @('-c', $job.src, '-o', $job.obj)) `
                                      -NoNewWindow -PassThru -RedirectStandardError $job.log
            $null = $job.proc.Handle  # WARNING: without it ExitCode stays empty (Windows PowerShell 5.1)
            $running += $job
        }
        Start-Sleep -Milliseconds 100
        foreach ($job in @($running | Where-Object { $_.proc.HasExited })) {
            if ($job.proc.ExitCode -ne 0) {
                $running | ForEach-Object { if (-not $_.proc.HasExited) { $_.proc.Kill() } }
                Get-Content $job.log | Write-Host
                Remove-Item $job.obj -ErrorAction SilentlyContinue
                exit 1
            }
        }
        $running = @($running | Where-Object { -not $_.proc.HasExited })
    }
    # NOTE: at the end, not as each one ends: PowerShell holds a log a moment after its compiler exits.
    $stale | ForEach-Object { Remove-Item $_.log -ErrorAction SilentlyContinue }
}

<#
 # whisper.cpp (third_party/whisper.cpp/VENDORED.txt): Speak's speech to text on this computer. Release flags and
 # the defines ggml's CMake uses on Windows; the CPU backend for AVX2 + FMA + F16C + BMI2 (2013 Intel, 2017 AMD
 # and later), not -march=native, so the program also runs on the computers it is copied to.
 #>
$whisper  = 'third_party/whisper.cpp'
$ggmlDefs = @('-O3', '-DNDEBUG', '-D_CRT_SECURE_NO_WARNINGS', '-D_XOPEN_SOURCE=600', '-DGGML_SCHED_MAX_COPIES=4',
              '-DGGML_USE_CPU', "-I$whisper/ggml/include", "-I$whisper/ggml/src")
$cpuDefs  = @('-msse4.2', '-mf16c', '-mfma', '-mbmi2', '-mavx', '-mavx2', '-DGGML_SSE42', '-DGGML_F16C',
              '-DGGML_FMA', '-DGGML_BMI2', '-DGGML_AVX', '-DGGML_AVX2', '-DGGML_USE_CPU_REPACK',
              "-I$whisper/ggml/src/ggml-cpu")
$whisperDefs = @("-I$whisper/include", "-I$whisper/src", '-include', "$whisper/build-config.h")
New-Item -ItemType Directory -Force build/whisper | Out-Null
$whisperJobs = foreach ($src in @(
        'ggml/src/ggml.c', 'ggml/src/ggml.cpp', 'ggml/src/ggml-alloc.c', 'ggml/src/ggml-backend.cpp',
        'ggml/src/ggml-backend-meta.cpp', 'ggml/src/ggml-opt.cpp', 'ggml/src/ggml-threading.cpp',
        'ggml/src/ggml-quants.c', 'ggml/src/gguf.cpp', 'ggml/src/ggml-backend-dl.cpp', 'ggml/src/ggml-backend-reg.cpp',
        'ggml/src/ggml-cpu/ggml-cpu.c', 'ggml/src/ggml-cpu/ggml-cpu.cpp', 'ggml/src/ggml-cpu/repack.cpp',
        'ggml/src/ggml-cpu/hbm.cpp', 'ggml/src/ggml-cpu/quants.c', 'ggml/src/ggml-cpu/traits.cpp',
        'ggml/src/ggml-cpu/amx/amx.cpp', 'ggml/src/ggml-cpu/amx/mmq.cpp', 'ggml/src/ggml-cpu/tiled/tiled.cpp',
        'ggml/src/ggml-cpu/tiled/tiled-kernel.cpp', 'ggml/src/ggml-cpu/binary-ops.cpp',
        'ggml/src/ggml-cpu/unary-ops.cpp', 'ggml/src/ggml-cpu/vec.cpp', 'ggml/src/ggml-cpu/ops.cpp',
        'ggml/src/ggml-cpu/arch/x86/quants.c', 'ggml/src/ggml-cpu/arch/x86/repack.cpp',
        'src/whisper.cpp', 'src/aneforge/whisper-aneforge.cpp')) {
    $c = $src.EndsWith('.c')
    @{
        src   = "$whisper/$src"
        obj   = 'build/whisper/' + ($src -replace '[/.]', '_') + '.o'  # by path: two of them are quants.c
        cc    = if ($c) { 'gcc' } else { 'g++' }
        flags = @(if ($c) { '-std=c11' } else { '-std=c++17' }) + $ggmlDefs +
                @(if ($src -like 'ggml/src/ggml-cpu/*') { $cpuDefs }) + @(if ($src -like 'src/*') { $whisperDefs })
    }
}
Invoke-Compile $whisperJobs

<#
 # src/speech/: the program's one door to speech to text (SpeechToText.hpp), and the only code that includes
 # whisper.h or Windows' speech headers. One object, rebuilt when any file of the folder changes.
 #>
Invoke-Compile @(@{
    src   = 'src/speech/SpeechToText.cpp'
    obj   = 'build/speech.o'
    cc    = 'g++'
    flags = $common + @('-Wall', "-I$whisper/include", "-I$whisper/ggml/include")
    deps  = @(Get-ChildItem src/speech -File | ForEach-Object { $_.FullName })
})
$speech = @('build/speech.o') + @($whisperJobs | ForEach-Object { $_.obj })

Write-Host "linking bin/agent_gui.exe"
# comdlg32 and shell32: the avatar's Import animation (Open dialog) and Open the avatar folder (src/sys/Sys.hpp).
# windowscodecs: Agent control's pictures of the screen (src/img/Img.hpp). runtimeobject and ole32: those too,
# and Windows' dictation; winmm: the microphone for whisper (both src/speech/).
& g++ @common -Wall src/gui/gui_main.cpp @objects @speech -o bin/agent_gui.exe -mwindows @link -ld3d11 -ld3dcompiler -ldxgi -ldwmapi -lgdi32 -limm32 -lcomdlg32 -lshell32 -lwindowscodecs -lruntimeobject -lole32 -lwinmm
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "linking bin/agent.exe"
& g++ @common -Wall src/cli/cli_main.cpp -o bin/agent.exe @link
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "linking bin/restore_config.exe"
& g++ @common -Wall src/tools/restore_config.cpp -o bin/restore_config.exe -static
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# A tool for tuning the agent's hormones without a model (src/bio/EndocrineSystem.hpp); not packaged.
Write-Host "linking bin/endocrine_sim.exe"
& g++ @common -Wall src/tools/endocrine_sim.cpp -o bin/endocrine_sim.exe -static
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# A tool for the avatar's files (src/anim/, src/renderer/) without the window; not packaged.
Write-Host "linking bin/avatar_render.exe"
& g++ @common -Wall src/tools/avatar_render.cpp -o bin/avatar_render.exe -static -ld3d11 -ld3dcompiler -ldxgi
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "done"
