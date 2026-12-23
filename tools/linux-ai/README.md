# Mozlumi Zenz Linux benchmark

Extract the benchmark archive into a writable folder on Debian 13 amd64 and
run `./run.sh` inside it. Python 3.11 or newer is required. No installation,
administrator access, network access, or Mozlumi profile is needed to run the
benchmark. Results are written in the extracted folder as `result.txt` and
`result.json`. Ctrl-C stops the benchmark and its own server.

The server starts twice, with 2 and 4 threads, and uses the same 256-token
context, disabled RAM prompt cache, loopback address and bearer authentication
as the macOS scorer. The tool reads startup time and RSS from the running
process. It times the spec-v1 generate and score routes directly, without IME
IPC or the scorer's legacy fallback. The default 2,000 ms spec-v1 deadline
allows measuring responses over 1,500 ms. `./run.sh --production-budget` uses
the nominal first-attempt budgets (1,000 ms for generation and about 700 ms
for score). The summary counts timeouts and other errors separately. Both are
included in elapsed time statistics. The full benchmark records per-request
HTTP status and elapsed time for failures and continues while the worker is
running. The synthetic smoke test requires every request to succeed.

The private benchmark uses the 170 Mac spec-v1 generation cases and the 77
two-candidate ranking cases from the same evaluation. The typo measurement
uses one fixed synthetic reading and four alternatives in every iteration.
The detailed result reports exact Mac/Linux output differences by case ID.
GitHub Actions uses five synthetic examples in `smoke.tsv` and does not receive
the private evaluation files.
