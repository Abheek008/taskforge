// Measures one thing once and prints one CSV line. bench/run_all.sh repeats and
// combines the measurements; see BENCHMARKS.md for how to read them.
//
//   taskforge_bench EXPERIMENT [name=value ...]
//
// It empties the jobs table, so it only runs on a database called "bench".
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <pqxx/pqxx>
#include <sys/resource.h>

#include "taskforge/client.h"
#include "taskforge/config.h"
#include "taskforge/job_repository.h"
#include "taskforge/log.h"
#include "taskforge/worker.h"

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

class Settings {
public:
    explicit Settings(std::map<std::string, std::string> given) : given_(std::move(given)) {}

    // Remembers every value it hands out, so the output says what was measured.
    int get(const std::string& name, int fallback) {
        const auto found = given_.find(name);
        const int value = found == given_.end() ? fallback : std::stoi(found->second);
        if (found != given_.end()) {
            given_.erase(found);
        }
        used_ += (used_.empty() ? "" : " ") + name + "=" + std::to_string(value);
        return value;
    }
    const std::string& used() const {
        if (!given_.empty()) {
            throw std::invalid_argument("unknown setting: " + given_.begin()->first);
        }
        return used_;
    }

private:
    std::map<std::string, std::string> given_;
    std::string used_;
};

double seconds_between(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double>(to - from).count();
}

// Nearest rank: the smallest value that at least this share does not exceed.
double percentile(std::vector<double>& values, double share) {
    if (values.empty()) {
        return -1;
    }
    std::sort(values.begin(), values.end());
    const auto rank = static_cast<std::size_t>(std::ceil(share * static_cast<double>(values.size())));
    return values[std::max<std::size_t>(rank, 1) - 1];
}

class Bench {
public:
    explicit Bench(std::string url) : url_(std::move(url)), admin_(url_) {
        if (std::string(admin_.dbname()) != "bench") {
            throw std::runtime_error("refusing to run: the database must be called \"bench\"");
        }
        run("TRUNCATE jobs RESTART IDENTITY");
        run("CHECKPOINT");  // so that an earlier run's writes are not charged to this one
    }

    // Without it, commits return before they are on disk, and a crash loses the
    // latest of them. Applies to connections made afterwards.
    void synchronous_commit(bool on) {
        run(std::string("ALTER DATABASE bench SET synchronous_commit = ") + (on ? "on" : "off"));
    }

    void run(const std::string& sql) { pqxx::nontransaction(admin_).exec(sql); }
    std::int64_t number(const std::string& sql) {
        return pqxx::nontransaction(admin_).exec(sql).one_field().as<std::int64_t>();
    }
    const std::string& url() const { return url_; }

    // Processor time used so far, in seconds: by the database's container, and
    // by this process.
    double database_cpu() {
        const auto text = pqxx::nontransaction(admin_)
                              .exec("SELECT pg_read_file('/sys/fs/cgroup/cpu.stat')")
                              .one_field().as<std::string>();
        return std::stod(text.substr(text.find("usage_usec ") + 11)) / 1e6;
    }
    static double own_cpu() {
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        const auto seconds = [](const timeval& t) {
            return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) / 1e6;
        };
        return seconds(usage.ru_utime) + seconds(usage.ru_stime);
    }

private:
    std::string url_;
    pqxx::connection admin_;
};

// How much something grew during the measured time, for each second of it.
struct Window {
    double per_second{};
    double database_cores{};
    double client_cores{};
};

Window measure(Bench& bench, const std::atomic<std::int64_t>& count, std::chrono::milliseconds warm_up,
               std::chrono::milliseconds length) {
    std::this_thread::sleep_for(warm_up);
    const double database_before = bench.database_cpu();
    const double client_before = Bench::own_cpu();
    const auto count_before = count.load();
    const auto start = Clock::now();
    std::this_thread::sleep_for(length);
    const auto count_after = count.load();
    const double elapsed = seconds_between(start, Clock::now());
    return {static_cast<double>(count_after - count_before) / elapsed,
            (bench.database_cpu() - database_before) / elapsed, (Bench::own_cpu() - client_before) / elapsed};
}

void print(const std::string& experiment, const std::string& settings,
           const std::vector<std::pair<std::string, double>>& results) {
    for (const auto& [name, value] : results) {
        std::cout << experiment << "," << settings << "," << name << "," << value << "\n";
    }
}

taskforge::HandlerRegistry handling(taskforge::Handler handler) {
    taskforge::HandlerRegistry registry;
    registry.add("bench", std::move(handler));
    return registry;
}

taskforge::WorkerOptions worker_options(const Bench& bench, int workers) {
    return {.database_url = bench.url(), .workers = workers};
}

// Jobs per second when there is always work waiting.
void throughput(Bench& bench, Settings& settings) {
    const int workers = settings.get("workers", 4);
    const std::chrono::milliseconds handler_time{settings.get("handler_ms", 0)};
    const int backlog = settings.get("backlog", 60'000);
    const int seconds = settings.get("seconds", 4);
    bench.synchronous_commit(settings.get("sync", 1) == 1);
    bench.run("INSERT INTO jobs (type) SELECT 'bench' FROM generate_series(1, " + std::to_string(backlog) + ")");
    bench.run("VACUUM ANALYZE jobs");

    std::atomic<std::int64_t> runs{0};
    taskforge::WorkerPool pool(worker_options(bench, workers),
                               handling([&](taskforge::JobContext& context) -> taskforge::Result {
                                   if (handler_time > 0ms) {
                                       context.sleep_for(handler_time);
                                   }
                                   ++runs;
                                   return taskforge::Success{};
                               }));
    pool.start();
    const auto window = measure(bench, runs, 1s, std::chrono::seconds{seconds});
    if (bench.number("SELECT count(*) FROM jobs WHERE status = 'pending'") == 0) {
        throw std::runtime_error("the backlog ran out, so the result would be too low");
    }
    pool.stop();
    print("throughput", settings.used(), {{"jobs_per_s", window.per_second},
                                          {"database_cores", window.database_cores},
                                          {"client_cores", window.client_cores}});
}

// Every job of a fixed set, to the last one, with the counts that must hold.
void drain(Bench& bench, Settings& settings) {
    const int jobs = settings.get("jobs", 10'000);
    const int workers = settings.get("workers", 8);
    bench.run("INSERT INTO jobs (type) SELECT 'bench' FROM generate_series(1, " + std::to_string(jobs) + ")");
    std::vector<std::atomic<int>> runs(static_cast<std::size_t>(jobs) + 1);
    std::atomic<std::int64_t> total{0};
    taskforge::WorkerPool pool(worker_options(bench, workers),
                               handling([&](taskforge::JobContext& context) -> taskforge::Result {
                                   ++runs[static_cast<std::size_t>(context.job().id)];
                                   ++total;
                                   return taskforge::Success{};
                               }));
    const auto start = Clock::now();
    pool.start();
    while (bench.number("SELECT count(*) FROM jobs WHERE status IN ('pending', 'running')") > 0 &&
           Clock::now() - start < 120s) {
        std::this_thread::sleep_for(20ms);
    }
    const double elapsed = seconds_between(start, Clock::now());
    pool.stop();
    double duplicates = 0;
    double never = 0;
    for (std::size_t id = 1; id < runs.size(); ++id) {
        duplicates += runs[id] > 1 ? 1 : 0;
        never += runs[id] == 0 ? 1 : 0;
    }
    const auto with = [&](const std::string& condition) {
        return static_cast<double>(bench.number("SELECT count(*) FROM jobs WHERE " + condition));
    };
    print("drain", settings.used(), {{"submitted", jobs}, {"claims", static_cast<double>(total)},
                                     {"claimed_twice", duplicates}, {"never_claimed", never},
                                     {"done", with("status = 'done'")}, {"dead", with("status = 'dead'")},
                                     {"remaining", with("status IN ('pending', 'running')")},
                                     {"seconds", elapsed}});
}

// What claiming several jobs at a time would gain. TaskForge claims one; this
// calls the repository directly, and completes each job by itself.
void claim_batch(Bench& bench, Settings& settings) {
    const int threads = settings.get("threads", 4);
    const int batch = settings.get("batch", 1);
    bench.run("INSERT INTO jobs (type) SELECT 'bench' FROM generate_series(1, 100000)");
    bench.run("VACUUM ANALYZE jobs");
    std::atomic<std::int64_t> done{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> workers;
    for (int i = 0; i < threads; ++i) {
        workers.emplace_back([&, i] {
            pqxx::connection connection(bench.url());
            while (!stop) {
                pqxx::nontransaction tx(connection);  // one round trip each, like the workers
                taskforge::JobRepository repository(tx);
                for (const auto& job : repository.claim({.worker_id = std::to_string(i), .limit = batch})) {
                    repository.complete(claim_of(job));
                    ++done;
                }
            }
        });
    }
    const auto window = measure(bench, done, 1s, 4s);
    stop = true;
    for (auto& worker : workers) {
        worker.join();
    }
    print("claim_batch", settings.used(), {{"jobs_per_s", window.per_second}});
}

// The price of asking the database anything at all.
void round_trip(Bench& bench, Settings& settings) {
    pqxx::connection connection(bench.url());
    pqxx::nontransaction tx(connection);
    std::vector<double> times;
    for (int i = 0; i < 5000; ++i) {
        const auto start = Clock::now();
        tx.exec("SELECT 1");
        times.push_back(seconds_between(start, Clock::now()) * 1000);
    }
    print("round_trip", settings.used(), {{"p50_ms", percentile(times, 0.50)}, {"p99_ms", percentile(times, 0.99)}});
}

// Transactions that each add some jobs, as fast as the clients can.
void enqueue(Bench& bench, Settings& settings) {
    const int clients = settings.get("clients", 4);
    const int jobs_per_transaction = settings.get("per_tx", 1);
    const bool notify = settings.get("notify", 1) == 1;
    const int payload_bytes = settings.get("payload", 100);
    bench.synchronous_commit(settings.get("sync", 1) == 1);
    std::atomic<std::int64_t> added{0};
    std::atomic<bool> stop{false};
    std::vector<std::vector<double>> times(static_cast<std::size_t>(clients));
    std::vector<std::thread> threads;
    for (int i = 0; i < clients; ++i) {
        threads.emplace_back([&, i] {
            pqxx::connection connection(bench.url());
            taskforge::NewJob job{.type = "bench", .notify = notify};
            job.payload["data"] = std::string(static_cast<std::size_t>(payload_bytes), 'x');
            while (!stop) {
                const auto start = Clock::now();
                pqxx::work tx(connection);
                for (int n = 0; n < jobs_per_transaction; ++n) {
                    taskforge::enqueue(tx, job);
                }
                tx.commit();
                times[static_cast<std::size_t>(i)].push_back(seconds_between(start, Clock::now()) * 1000);
                added += jobs_per_transaction;
            }
        });
    }
    const auto window = measure(bench, added, 1s, 4s);
    stop = true;
    for (auto& thread : threads) {
        thread.join();
    }
    std::vector<double> all;
    for (const auto& some : times) {
        all.insert(all.end(), some.begin(), some.end());
    }
    print("enqueue", settings.used(), {{"jobs_per_s", window.per_second},
                                       {"tx_p50_ms", percentile(all, 0.50)}, {"tx_p99_ms", percentile(all, 0.99)},
                                       {"database_cores", window.database_cores}});
}

// Pushes many jobs through a nearly empty queue and shows, step by step, how the
// table grows and what that does to claiming. The three calls are the ones that
// a producer and a worker make.
void churn(Bench& bench, Settings& settings) {
    const int jobs = settings.get("jobs", 300'000);
    const int steps = settings.get("steps", 6);
    const bool autovacuum = settings.get("autovacuum", 1) == 1;
    const bool old_transaction = settings.get("old_tx", 0) == 1;
    const std::string used = settings.used();
    bench.run(std::string("ALTER TABLE jobs SET (autovacuum_enabled = ") + (autovacuum ? "true)" : "false)"));

    // Somebody's forgotten session. Nothing that died after it began can be
    // cleaned up while it stays open.
    pqxx::connection forgotten(bench.url());
    pqxx::nontransaction session(forgotten);
    if (old_transaction) {
        session.exec("BEGIN ISOLATION LEVEL REPEATABLE READ; SELECT count(*) FROM jobs");
    }
    constexpr int clients = 8;
    for (int step = 1; step <= steps; ++step) {
        std::vector<std::vector<double>> times(clients);
        std::vector<std::thread> threads;
        const auto start = Clock::now();
        for (int i = 0; i < clients; ++i) {
            threads.emplace_back([&, i] {
                pqxx::connection connection(bench.url());
                pqxx::nontransaction tx(connection);
                taskforge::JobRepository repository(tx);
                const taskforge::NewJob job{.type = "bench", .notify = false};
                for (int n = 0; n < jobs / steps / clients; ++n) {
                    repository.insert(job);
                    const auto before = Clock::now();
                    const auto claimed = repository.claim({.worker_id = std::to_string(i)});
                    times[static_cast<std::size_t>(i)].push_back(seconds_between(before, Clock::now()) * 1000);
                    for (const auto& one : claimed) {
                        repository.complete(claim_of(one));
                    }
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        const double elapsed = seconds_between(start, Clock::now());
        std::vector<double> all;
        for (const auto& some : times) {
            all.insert(all.end(), some.begin(), some.end());
        }
        bench.run("SELECT pg_stat_force_next_flush()");
        const auto megabytes = [&](const std::string& expression) {
            return static_cast<double>(bench.number("SELECT " + expression)) / 1048576;
        };
        const std::string at = "after_" + std::to_string(step * (jobs / steps)) + "_";
        print("churn", used, {{at + "jobs_per_s", (jobs / steps) / elapsed},
                              {at + "claim_p50_ms", percentile(all, 0.50)},
                              {at + "claim_p99_ms", percentile(all, 0.99)},
                              {at + "table_mb", megabytes("pg_table_size('jobs')")},
                              {at + "claim_index_mb", megabytes("pg_relation_size('jobs_claim')")},
                              {at + "all_indexes_mb", megabytes("pg_indexes_size('jobs')")},
                              {at + "dead_rows", static_cast<double>(bench.number(
                                  "SELECT n_dead_tup FROM pg_stat_user_tables WHERE relname = 'jobs'"))}});
    }
    bench.run("ALTER TABLE jobs RESET (autovacuum_enabled)");
}

// Calls every query once on a table of a million jobs. bench/plans.sh lets
// PostgreSQL log the plan that it really used for each.
void plans(Bench& bench, Settings& settings) {
    settings.used();
    bench.run(R"(
        INSERT INTO jobs (type, status, attempts, completed_at)
            SELECT 't', 'done', 1, now() FROM generate_series(1, 900000);
        INSERT INTO jobs (type, priority, run_at, idempotency_key)
            SELECT 't', i % 3, now() - i * interval '1 ms', 'key-' || i FROM generate_series(1, 90000) i;
        INSERT INTO jobs (type, priority, run_at)
            SELECT 't', 2, now() + i * interval '1 s' FROM generate_series(1, 9000) i;
        INSERT INTO jobs (type, status, attempts, lease_owner, lease_until, heartbeat_at)
            SELECT 't', 'running', 1, 'w', now() + (i - 20) * interval '1 min', now() FROM generate_series(1, 200) i;
        INSERT INTO jobs (type, status, attempts, max_attempts, completed_at)
            SELECT 't', 'dead', 5, 5, now() FROM generate_series(1, 800);
    )");
    bench.run("VACUUM ANALYZE jobs");
    bench.run("ALTER DATABASE bench SET session_preload_libraries = 'auto_explain'");
    bench.run("ALTER DATABASE bench SET auto_explain.log_min_duration = 0");
    bench.run("ALTER DATABASE bench SET auto_explain.log_analyze = on");
    bench.run("ALTER DATABASE bench SET auto_explain.log_buffers = on");

    pqxx::connection connection(bench.url());
    pqxx::nontransaction tx(connection);
    taskforge::JobRepository repository(tx);
    const auto title = [&](const std::string& name) { tx.exec("DO $$ BEGIN RAISE LOG 'PLAN OF: " + name + "'; END $$"); };
    title("claim by priority");
    const auto claimed = repository.claim({.worker_id = "w"});
    title("claim the longest due");
    repository.claim({.worker_id = "w", .order = taskforge::ClaimOrder::LongestDue});
    title("renew one lease");
    repository.renew({claim_of(claimed.at(0))}, 30s);
    title("complete");
    repository.complete(claim_of(claimed.at(0)));
    title("reap");
    repository.reap(100, {});
    title("find by idempotency key");
    repository.find_id_by_key("default", "key-5");
    title("list dead jobs of a queue");
    repository.list({.queue = "default", .status = taskforge::JobStatus::Dead});
    title("list running jobs");
    repository.list({.status = taskforge::JobStatus::Running});
    title("list done jobs of a queue without any");
    repository.list({.queue = "empty", .status = taskforge::JobStatus::Done});
    title("queue statistics for the metrics");
    repository.queue_stats();
    title("end");
    bench.run("ALTER DATABASE bench RESET ALL");
}

// Jobs are added at a constant rate that does not slow down when the system
// does. Times count from when each job *should* have been added, so waiting is
// never hidden ("coordinated omission").
void latency(Bench& bench, Settings& settings) {
    const int rate = settings.get("rate", 100);
    const int workers = settings.get("workers", 4);
    const bool notify = settings.get("notify", 1) == 1;
    const std::chrono::milliseconds poll{settings.get("poll_ms", 500)};
    const std::chrono::milliseconds handler_time{settings.get("handler_ms", 0)};
    const int payload_bytes = settings.get("payload", 100);
    const int seconds = settings.get("seconds", 8);
    const bool show_depth = settings.get("depth", 0) == 1;
    const std::string used = settings.used();
    constexpr int warm_up_seconds = 2;
    const int jobs = rate * (seconds + warm_up_seconds);

    std::vector<double> started(static_cast<std::size_t>(jobs), -1);
    std::vector<double> finished(static_cast<std::size_t>(jobs), -1);
    std::vector<double> sent(static_cast<std::size_t>(jobs), -1);
    std::atomic<int> handled{0};
    const auto begin = Clock::now() + 500ms;
    const auto due = [&](int n) {
        return begin + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(n) / rate));
    };
    auto options = worker_options(bench, workers);
    options.listen = notify;
    options.poll_interval = poll;
    taskforge::WorkerPool pool(options, handling([&](taskforge::JobContext& context) -> taskforge::Result {
        const int n = context.job().payload.at("n").get<int>();
        started[static_cast<std::size_t>(n)] = seconds_between(due(n), Clock::now()) * 1000;
        if (handler_time > 0ms) {
            context.sleep_for(handler_time);
        }
        finished[static_cast<std::size_t>(n)] = seconds_between(due(n), Clock::now()) * 1000;
        ++handled;
        return taskforge::Success{};
    }));
    pool.start();

    // Enough senders that one slow commit does not delay the next job. One
    // thread watches the clock for all of them without sleeping at the end: a
    // sleeping thread can be woken many milliseconds late, and that would be
    // counted as TaskForge's delay.
    std::mutex mutex;
    std::condition_variable job_due;
    int released = 0;  // jobs whose time has come; guarded by mutex
    int next = 0;      // the next of them to send; guarded by mutex
    std::vector<double> late(static_cast<std::size_t>(jobs), 0);
    std::thread clock([&] {
        for (int n = 0; n < jobs; ++n) {
            if (due(n) - Clock::now() > 30ms) {
                std::this_thread::sleep_until(due(n) - 25ms);
            }
            while (Clock::now() < due(n)) {
                std::this_thread::yield();
            }
            {
                const std::lock_guard lock(mutex);
                ++released;
            }
            job_due.notify_one();
        }
    });
    std::vector<std::thread> senders;
    for (int i = 0; i < 16; ++i) {
        senders.emplace_back([&] {
            pqxx::connection connection(bench.url());
            const std::string data(static_cast<std::size_t>(payload_bytes), 'x');
            while (true) {
                int n = 0;
                {
                    std::unique_lock lock(mutex);
                    job_due.wait(lock, [&] { return next < released || next == jobs; });
                    if (next == jobs) {
                        job_due.notify_all();
                        return;
                    }
                    n = next++;
                }
                late[static_cast<std::size_t>(n)] = seconds_between(due(n), Clock::now()) * 1000;
                pqxx::work tx(connection);
                taskforge::enqueue(tx, {.type = "bench", .payload = {{"n", n}, {"data", data}}, .notify = notify});
                tx.commit();
                sent[static_cast<std::size_t>(n)] = seconds_between(due(n), Clock::now()) * 1000;
            }
        });
    }
    std::int64_t deepest = 0;
    const auto give_up = due(jobs) + 30s;
    int second = 0;
    while (handled < jobs && Clock::now() < give_up) {
        const auto depth = bench.number("SELECT count(*) FROM jobs WHERE status = 'pending'");
        deepest = std::max(deepest, depth);
        if (show_depth) {
            print("depth", used, {{"t" + std::to_string(static_cast<int>(seconds_between(begin, Clock::now()))),
                                   static_cast<double>(depth)}});
            std::this_thread::sleep_until(begin + std::chrono::seconds{++second});
        } else {
            std::this_thread::sleep_for(200ms);
        }
        if (show_depth && Clock::now() > due(jobs)) {
            break;  // an overloaded run would take long to empty the queue
        }
    }
    clock.join();
    for (auto& sender : senders) {
        sender.join();
    }
    pool.stop();

    const auto measured = [&](const std::vector<double>& all) {
        std::vector<double> kept;
        for (std::size_t n = static_cast<std::size_t>(rate * warm_up_seconds); n < all.size(); ++n) {
            if (all[n] >= 0) {
                kept.push_back(all[n]);
            }
        }
        return kept;
    };
    auto start_times = measured(started);
    auto finish_times = measured(finished);
    auto send_times = measured(sent);
    auto late_times = measured(late);
    print("latency", used, {{"start_p50_ms", percentile(start_times, 0.50)},
                            {"start_p95_ms", percentile(start_times, 0.95)},
                            {"start_p99_ms", percentile(start_times, 0.99)},
                            {"start_max_ms", percentile(start_times, 1.0)},
                            {"finish_p50_ms", percentile(finish_times, 0.50)},
                            {"finish_p99_ms", percentile(finish_times, 0.99)},
                            {"enqueue_p50_ms", percentile(send_times, 0.50)},
                            {"enqueue_p99_ms", percentile(send_times, 0.99)},
                            {"generator_late_p50_ms", percentile(late_times, 0.50)},
                            {"generator_late_p99_ms", percentile(late_times, 0.99)},
                            {"samples", static_cast<double>(start_times.size())},
                            {"not_run", static_cast<double>(jobs - handled)},
                            {"deepest_queue", static_cast<double>(deepest)}});
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::map<std::string, std::function<void(Bench&, Settings&)>> experiments{
        {"throughput", throughput}, {"drain", drain}, {"claim_batch", claim_batch},
        {"enqueue", enqueue}, {"latency", latency}, {"round_trip", round_trip},
        {"churn", churn}, {"plans", plans}};
    try {
        const auto experiment = experiments.find(argc > 1 ? argv[1] : "");
        if (experiment == experiments.end()) {
            std::cerr << "Usage: taskforge_bench throughput|drain|claim_batch|enqueue|latency|round_trip|churn|plans [name=value ...]\n";
            return 2;
        }
        std::map<std::string, std::string> given;
        for (int i = 2; i < argc; ++i) {
            const std::string argument = argv[i];
            const auto equals = argument.find('=');
            if (equals == std::string::npos) {
                throw std::invalid_argument("expected name=value: " + argument);
            }
            given[argument.substr(0, equals)] = argument.substr(equals + 1);
        }
        taskforge::configure_logging("error");
        Bench bench(taskforge::load_config().database_url);
        Settings settings(given);
        experiment->second(bench, settings);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "taskforge_bench: " << error.what() << "\n";
        return 1;
    }
}
