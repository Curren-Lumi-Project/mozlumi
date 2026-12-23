"""Build two isolated copies of the real named-pipe workers on disposable CI."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import urllib.request

base = Path(os.environ["RUNNER_TEMP"]) / "comparison"
tools = base / "tools"
src = Path("src")
pkg = src / "zenz_scorer"
old = Path("_before/src")
runtime = Path("win32/installer/zenz_runtime")
lock = json.loads((src / "zenz_runtime/llama_runtime.lock.json").read_text())
current = int(os.environ.get("MOZLUMI_COMPARE_BUILD", "124"))
if current not in (124, 125):
    raise ValueError("Unexpected build")
target = pkg / "BUILD.bazel"
saved = target.read_bytes()
rule = saved.decode().split('name = "mozc_zenz_scorer",', 1)[1].split('\n)', 1)[0]
assert rule.count('"main.cc"') == 1
targets = ["//converter:converter_main", "//data_manager/oss:mozc.data"]
tools.mkdir(parents=True)


def bazel(*args):
    # On hosted Windows, bazelisk can be a .cmd shim.
    exe = shutil.which("bazelisk")
    if not exe:
        raise RuntimeError("Missing Bazelisk")
    sp.run([exe, *args], cwd=src, check=True)


def verified_copy(source, dest, sha):
    if hashlib.sha256(source.read_bytes()).hexdigest() != sha.lower():
        raise ValueError(source)
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, dest)


def instrument(source):
    # Temporary benchmark targets only. Never include input, output, or keys.
    def replace(a, b):
        nonlocal source
        if source.count(a) != 1:
            raise ValueError(a)
        source = source.replace(a, b)

    replace('bool HttpPostLlamaCompletionBody(', """
static thread_local std::string bench_trace;
bool HttpPostLlamaCompletionBody(""")
    replace("const std::string& debug,\n    PipeDeadline deadline) {", """
    const std::string& reason, PipeDeadline deadline) {
  const std::string debug = reason + bench_trace;""")
    handle = "void HandleClient(HANDLE pipe, const Options& options, PipeDeadline deadline) {"
    replace(handle, handle + "\n  bench_trace.clear();")
    replace("if (!HttpPostLlamaCompletionBody(options, port, body, job.timeout_msec,", """
  bench_trace += ";grammar_budget=" + std::to_string(job.timeout_msec)
                 + ",limit=" + std::to_string(job.n_predict);
  if (!HttpPostLlamaCompletionBody(options, port, body, job.timeout_msec,""")
    replace("&response_body, &debug)) {", """&response_body, &debug)) {
    bench_trace += "," + debug;""")
    replace("result.content.clear();", """
    bench_trace += ",parse_failed";
    result.content.clear();""")
    replace("result.ok = true;", """
  bench_trace += ",tokens=" + std::to_string(result.tokens.size());
  result.ok = true;""")
    if "BuildSpecBody(" in source:
        replace("if (!HttpPostLlamaCompletionBody(options, req.port,", """
    bench_trace += ";spec_budget=" + std::to_string(req.timeout_msec);
    if (!HttpPostLlamaCompletionBody(options, req.port,""")
        replace("&result.scores)) return result;", """&result.scores)) {
      bench_trace += result.debug.empty() ? ",parse_failed" : "," + result.debug;
      return result;
    }""")
    # Windows kills the server through the scorer's job on exit. Also
    # watch the host in case its console is closed before PS runs finally.
    replace("int wmain() {", """
int wmain() {
  DWORD parent = GetEnvInt(L"MOZLUMI_BENCH_PARENT", 0);
  if (parent) {
    HANDLE host = OpenProcess(SYNCHRONIZE, FALSE, parent);
    if (!host) return 1;
    std::thread([host] {
      WaitForSingleObject(host, INFINITE);
      TerminateProcess(GetCurrentProcess(), 1);
    }).detach();
  }""")
    return source


if os.getenv("BENCH_REUSE"):
    # Only populated from a matching immutable run by the MSI workflow.
    for path in ("123/scorer.exe", "124/scorer.exe", "converter_main.exe",
                 "mozc.data", "id.def"):
        source = Path(os.environ["BENCH_REUSE"]) / "tools" / path
        (tools / path).parent.mkdir(exist_ok=True)
        shutil.copyfile(source, tools / path)
else:
    try:
        for v, tree in [(123, old), (current, src)]:
            # Isolate pipes and mutexes from any installed application.
            source = (tree / "zenz_scorer/main.cc").read_text(encoding="utf-8")
            source = source.replace('mozlumi_zenz_scorer";',
                                    f'mozlumi_bench{v}_" + std::to_wstring(GetCurrentProcessId());')
            source = source.replace('constexpr wchar_t kDefaultPipeName[]',
                                    'const std::wstring kDefaultPipeName')
            source = source.replace('MozlumiZenzScorerSingleInstance";',
                                    f'MozlumiBench{v}_" + std::to_wstring(GetCurrentProcessId());')
            source = source.replace('constexpr wchar_t kSingleInstanceMutexName[]',
                                    'const std::wstring kSingleInstanceMutexName')
            source = source.replace('TRUE, kSingleInstanceMutexName);',
                                    'TRUE, kSingleInstanceMutexName.c_str());')
            assert f'mozlumi_bench{v}_' in source and f'MozlumiBench{v}_' in source
            (pkg / f"bench{v}.cc").write_text(instrument(source), encoding="utf-8")
            new_rule = rule.replace('"main.cc"', f'"bench{v}.cc"')
            with target.open("a", encoding="utf-8") as f:
                f.write(f'\nmozc_cc_binary(\n    name = "bench{v}",{new_rule}\n)\n')
            targets.append(f"//zenz_scorer:bench{v}")
        bazel("clean")
        bazel("build", "--config", "release_build", *targets)
        out = src / "bazel-bin"
        for v in (123, current):
            dest = tools / str(v)
            dest.mkdir()
            shutil.copyfile(out / f"zenz_scorer/bench{v}.exe", dest / "scorer.exe")
        for path in (out / "converter/converter_main.exe", out / "data_manager/oss/mozc.data",
                     src / "data/dictionary_oss/id.def"):
            shutil.copyfile(path, tools / path.name)
    finally:
        target.write_bytes(saved)
        for v in (123, current):
            (pkg / f"bench{v}.cc").unlink(missing_ok=True)

for v, tree in [(123, old), (current, src)]:
    dest = tools / str(v)
    verified_copy(tree / runtime / "x64/llama-server.exe", dest / "llama-server.exe",
                  lock["windows"]["x64"]["sha256"] if v == current else
                  "35b953c97f870cbd7426dc865783be36090f841c273ae779bd098e9f080f3735")
    model = Path(lock["model"]["windows_file"])
    verified_copy(model, dest / "models" / model.name, lock["model"]["sha256"])

url = ("https://raw.githubusercontent.com/azooKey/AJIMEE-Bench/"
       "401666cd56d1a570c2021798b64b6da4396bfd45/JWTD_v2/v1/evaluation_items.json")
cases = urllib.request.urlopen(url, timeout=40).read()
assert hashlib.sha256(cases).hexdigest() == "e9eb668fd6aa14b1e26436f429b5550108af0a1dfd443b8cea0bcb3ab3028fca"
assert len(json.loads(cases)) == 200
(base / "cases.json").write_bytes(cases)
shutil.copyfile(Path(__file__).with_name("compare_windows.ps1"), base / "compare_windows.ps1")
bazel("clean")
