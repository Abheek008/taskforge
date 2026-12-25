# Raw results

Every line is one measurement: repetition, experiment, settings, metric, value. `bench/summarize.py FILE` prints medians.

| File | What it is |
|---|---|
| `final.csv` | All experiments on the current code |
| `latency.csv` | All latency experiments on the current code, with the corrected load generator |
| `http.csv` | The REST API under Vegeta |
| `compare-statements.csv` | Builds taking turns: before the optimisation, after it, and with prepared statements |
| `churn.csv` | Table growth, and the forgotten transaction |
| `plans.txt` | Query plans on a million jobs |
| `*.profile.txt` | Query times and waits; `baseline` is before the optimisation |
| `chaos*.csv` | One line for each chaos run |
| `baseline.csv` | All experiments before the optimisation |
| `round-trips.csv` | A first, unfair comparison, spoiled by a background program. Kept, not used |
| `*.environment.txt` | The computer, versions and build used |

**Do not use the `latency` and `depth` lines of `baseline.csv` and `final.csv`.** The load generator slept until each job was due, and macOS woke it 5 to 8 ms late, which was counted as TaskForge's delay. `latency.csv` replaces them, and records the generator's own lateness.
