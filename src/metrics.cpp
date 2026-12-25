#include "taskforge/metrics.h"

#include <mutex>
#include <set>

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>
#include <prometheus/text_serializer.h>

namespace taskforge {

using prometheus::Counter;
using prometheus::Family;
using prometheus::Gauge;
using prometheus::Histogram;

struct Metrics::Impl {
    prometheus::Registry registry;

    Family<Counter>& counter(const std::string& name, const std::string& help) {
        return prometheus::BuildCounter().Name("taskforge_" + name).Help(help).Register(registry);
    }
    Family<Gauge>& gauge(const std::string& name, const std::string& help) {
        return prometheus::BuildGauge().Name("taskforge_" + name).Help(help).Register(registry);
    }
    Family<Histogram>& histogram(const std::string& name, const std::string& help) {
        return prometheus::BuildHistogram().Name("taskforge_" + name).Help(help).Register(registry);
    }

    const Histogram::BucketBoundaries seconds{0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5,
                                              1,     2.5,   5,    10,    30,   60,  300,  900};

    Family<Counter>& enqueued =
        counter("jobs_enqueued_total", "Enqueue requests through the API, by whether a new job was created");
    Family<Counter>& completed = counter("jobs_completed_total", "Jobs finished successfully");
    Family<Counter>& failures = counter("job_failures_total", "Attempts that a handler failed");
    Family<Counter>& retries =
        counter("job_retries_total", "Attempts that ended with the job queued to try again");
    Family<Counter>& dead = counter("jobs_dead_total", "Jobs that became dead");
    Family<Counter>& given_back =
        counter("jobs_given_back_total", "Jobs returned to the queue because the worker was stopping");
    Family<Counter>& discarded =
        counter("results_discarded_total", "Results not saved because the worker no longer held the lease");
    Family<Counter>& expired =
        counter("leases_expired_total", "Expired leases found by this process, by the job's new status");
    Counter& heartbeat_failures =
        counter("heartbeat_failures_total", "Heartbeats that could not reach the database").Add({});

    Family<Gauge>& depth = gauge(
        "queue_depth", "Jobs in the database by status; the same in every process, so use max, not sum");
    Family<Gauge>& oldest = gauge("oldest_due_job_age_seconds",
                                  "How long the oldest due job has waited; the same in every process");
    Gauge& slots = gauge("worker_slots", "Worker threads in this process").Add({});
    Gauge& busy = gauge("worker_slots_busy", "Worker threads running a job").Add({});
    Gauge& overdue = gauge("worker_slots_overdue",
                           "Worker threads still running a job that they no longer own or that ran too long")
                         .Add({});

    Family<Histogram>& wait =
        histogram("enqueue_to_start_seconds", "Time from when a job was due until its first attempt began");
    Family<Histogram>& execution = histogram("execution_seconds", "Time spent in handlers");

    // What a reaper can count, at zero.
    void declare_recovery(const std::string& queue) {
        retries.Add({{"queue", queue}});
        dead.Add({{"queue", queue}});
        for (const auto status : {JobStatus::Pending, JobStatus::Dead}) {
            expired.Add({{"queue", queue}, {"now", std::string(to_string(status))}});
        }
    }

    std::mutex mutex;
    std::set<std::string> known_queues;  // guarded by mutex
};

Metrics::Metrics() : impl_(std::make_unique<Impl>()) {}
Metrics::~Metrics() = default;

void Metrics::enqueued(const std::string& queue, bool created) {
    impl_->enqueued.Add({{"queue", queue}, {"result", created ? "created" : "duplicate"}}).Increment();
}

void Metrics::started() {
    impl_->busy.Increment();
}

void Metrics::waited(const std::string& queue, double seconds) {
    impl_->wait.Add({{"queue", queue}}, impl_->seconds).Observe(seconds);
}

void Metrics::executed(const std::string& queue, const std::string& type, const std::string& outcome,
                       double seconds) {
    impl_->busy.Decrement();
    impl_->execution.Add({{"queue", queue}, {"type", type}, {"outcome", outcome}}, impl_->seconds)
        .Observe(seconds);
}

void Metrics::completed(const std::string& queue, const std::string& type) {
    impl_->completed.Add({{"queue", queue}, {"type", type}}).Increment();
}

void Metrics::failed(const std::string& queue, const std::string& type, JobStatus now) {
    impl_->failures.Add({{"queue", queue}, {"type", type}}).Increment();
    (now == JobStatus::Dead ? impl_->dead : impl_->retries).Add({{"queue", queue}}).Increment();
}

void Metrics::given_back(const std::string& queue) {
    impl_->given_back.Add({{"queue", queue}}).Increment();
}

void Metrics::result_discarded(const std::string& queue) {
    impl_->discarded.Add({{"queue", queue}}).Increment();
}

void Metrics::lease_expired(const ReapedJob& job) {
    impl_->expired.Add({{"queue", job.queue}, {"now", std::string(to_string(job.status))}}).Increment();
    (job.status == JobStatus::Dead ? impl_->dead : impl_->retries).Add({{"queue", job.queue}}).Increment();
}

void Metrics::heartbeat_failed() {
    impl_->heartbeat_failures.Increment();
}

void Metrics::declare(const std::string& queue, const std::vector<std::string>& types) {
    for (auto* family : {&impl_->given_back, &impl_->discarded}) {
        family->Add({{"queue", queue}});
    }
    impl_->declare_recovery(queue);
    for (const auto& type : types) {
        impl_->completed.Add({{"queue", queue}, {"type", type}});
        impl_->failures.Add({{"queue", queue}, {"type", type}});
    }
}

void Metrics::set_worker_slots(int count) {
    impl_->slots.Set(count);
}

void Metrics::set_overdue_handlers(int count) {
    impl_->overdue.Set(count);
}

void Metrics::set_queue_stats(const std::vector<QueueStats>& stats) {
    const std::lock_guard lock(impl_->mutex);
    // A queue that has emptied is missing from stats, so reset it to zero.
    std::set<std::string> missing = impl_->known_queues;
    const auto set = [this](const QueueStats& queue) {
        impl_->depth.Add({{"queue", queue.queue}, {"status", "pending"}})
            .Set(static_cast<double>(queue.pending));
        impl_->depth.Add({{"queue", queue.queue}, {"status", "running"}})
            .Set(static_cast<double>(queue.running));
        impl_->depth.Add({{"queue", queue.queue}, {"status", "dead"}}).Set(static_cast<double>(queue.dead));
        impl_->oldest.Add({{"queue", queue.queue}}).Set(queue.oldest_due_seconds);
    };
    for (const auto& queue : stats) {
        set(queue);
        missing.erase(queue.queue);
        // This process may recover jobs of any queue, not only of its own.
        if (impl_->known_queues.insert(queue.queue).second) {
            impl_->declare_recovery(queue.queue);
        }
    }
    for (const auto& name : missing) {
        set(QueueStats{.queue = name});
    }
}

std::string Metrics::render() const {
    return prometheus::TextSerializer().Serialize(impl_->registry.Collect());
}

}  // namespace taskforge
