#include <string_view>

#include <boost/stacktrace.hpp>

#include <userver/engine/async.hpp>
#include <userver/engine/condition_variable.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/wait_all_checked.hpp>
#include <userver/tracing/span.hpp>
#include <userver/utils/async.hpp>

#include <userver/gdb_tests/stub.hpp>

USERVER_NAMESPACE_BEGIN

// [RE_DQSP] and [RE_DQNSP] are replaced within gen_gdb_printers_tests.py

__attribute__((noinline)) static void TestNonCoroutineCtx() {
    TEST_COMMAND(
        "assert_matches('Task ID[RE_DQSP]+State[RE_DQSP]+Span name', gdb.execute('utask list', to_string=True))"
    );
    TEST_COMMAND("assert_matches('No tasks found', gdb.execute('utask apply all bt', to_string=True))");
}

__attribute__((noinline)) static void TestSingleCoroutine() {
    engine::RunStandalone([&] {
        NotOptimized<void*> current_task = engine::current_task::impl::GetRawCurrentTaskContext();
        auto span_name = tracing::Span::CurrentSpan().GetName();
        TEST_COMMAND(
            "current_task = str(gdb.parse_and_eval('current_task'))\n"
            "span_name = re.escape(str(gdb.parse_and_eval('span_name')).strip('\"'))\n"
            "assert_matches(\n"
            "   f'Task ID[RE_DQSP]+State[RE_DQSP]+Span name\\n{current_task}[RE_DQSP]+running[RE_DQSP]+{span_name}',\n"
            "   gdb.execute('utask list', to_string=True)\n"
            ")"
        );
        DoNotOptimize(current_task);
        DoNotOptimize(span_name);

        auto current_frames = boost::stacktrace::stacktrace().as_vector();
        std::vector<const void*> addresses;
        addresses.reserve(current_frames.size());
        for (auto& frame : current_frames) {
            addresses.push_back(frame.address());
        }
        TEST_COMMAND(
            "def get_backtrace(task: str):\n"
            "   return gdb.execute(f'utask apply {task} bt -frame-info location-and-address', to_string=True)\n"
            "bracktrace_all = get_backtrace('all')\n"
            "backtrace_by_id = get_backtrace(str(gdb.parse_and_eval('current_task')))\n"
            "backtrace_by_span = get_backtrace('span')\n"
            "addresses_regexp = '.*'.join(\n"
            "   f'{int(addr):#0{18}x}'\n"
            "   for _, addr in list(gdb.default_visualizer(gdb.parse_and_eval('addresses')).children())[1:]\n"
            ")\n"
            "assert_matches(addresses_regexp, bracktrace_all, re.DOTALL)\n"
            "assert_matches(addresses_regexp, backtrace_by_id, re.DOTALL)\n"
            "assert_matches(addresses_regexp, backtrace_by_span, re.DOTALL)\n"
            "try:\n"
            "   gdb.execute('utask apply non_existent_task bt')\n"
            "except gdb.error as e:\n"
            "   assert_matches('Task \"non_existent_task\" not found', str(e))\n"
            "else:\n"
            "   assert False, 'error was expected'"
        );
        DoNotOptimize(addresses);
    });
}

__attribute__((noinline)) static void TestSleepingCoroutine(bool no_span = false) {
    engine::RunStandalone([&] {
        NotOptimized<void*> root_coro = engine::current_task::impl::GetRawCurrentTaskContext();
        const std::string root_coro_name{tracing::Span::CurrentSpan().GetName()};
        auto root_stacktrace = boost::stacktrace::stacktrace();
        auto payload = [&] {
            NotOptimized<void*> new_coro = engine::current_task::impl::GetRawCurrentTaskContext();
            NotOptimized<void*> root_coro_addr = root_coro;
            NotOptimized<bool> no_span_not_optimized = no_span;
            TEST_COMMAND(
                "no_span = bool(gdb.parse_and_eval('no_span_not_optimized'))\n"
                "new_coro_span = 'new_coro' if not no_span else ''\n"
                "assert_matches(\n"
                "   'Task ID[RE_DQSP]+State[RE_DQSP]+Span name\\n'\n"
                "   f'{gdb.parse_and_eval(\"root_coro_addr\")}[RE_DQSP]+suspended[RE_DQSP]+span\\n'\n"
                "   f'{gdb.parse_and_eval(\"new_coro\")}[RE_DQSP]+running[RE_DQSP]+{new_coro_span}',\n"
                "   gdb.execute('utask list', to_string=True)\n"
                ")\n"
                "matching_tasks = gdb.execute('utask list -n ^span$', to_string=True).splitlines()[1:]\n"
                "assert [task.split() for task in matching_tasks] == [\n"
                "    [str(gdb.parse_and_eval('root_coro_addr')), 'suspended', 'span'],\n"
                "]"
            );
            std::vector<const void*> root_frames_addrs;
            root_frames_addrs.reserve(root_stacktrace.size());
            for (auto& frame : root_stacktrace.as_vector()) {
                root_frames_addrs.push_back(frame.address());
            }
            TEST_COMMAND(
                "root_coro_addr = gdb.parse_and_eval('root_coro_addr')\n"
                "backtrace = gdb.execute(\n"
                "   f'utask apply {root_coro_addr} bt -frame-info location-and-address', to_string=True\n"
                ")\n"
                "root_frames_addrs = gdb.parse_and_eval('root_frames_addrs')\n"
                "addresses_regexp = '.*'.join(\n"
                "   f'{int(addr):#0{18}x}'\n"
                "   for _, addr in list(gdb.default_visualizer(root_frames_addrs).children())[1:]\n"
                ")\n"
                "assert_matches(addresses_regexp, backtrace, re.DOTALL)"
            );
            DoNotOptimize(new_coro);
            DoNotOptimize(root_coro_addr);
            DoNotOptimize(no_span_not_optimized);
            DoNotOptimize(root_frames_addrs);
        };
        if (no_span) {
            engine::AsyncNoTracing(payload).Wait();
        } else {
            utils::Async("new_coro", payload).Wait();
        }
    });
}

__attribute__((noinline)) static void TestMultipleCoroutines(int tasks_cnt = 11, int threads = 1) {
    engine::RunStandalone(threads, [&] {
        engine::Mutex mutex;
        std::atomic<int> cnt = 0;
        std::atomic<bool> finished = false;
        engine::ConditionVariable cv;
        std::vector<engine::TaskWithResult<void>> tasks;
        tasks.reserve(tasks_cnt);

        std::unique_lock lock(mutex);
        for (int i = 0; i < tasks_cnt; ++i) {
            tasks.emplace_back(utils::Async("task_" + std::to_string(i), [&] {
                engine::Yield();
                if (cnt.fetch_add(1) == tasks_cnt - 1) {
                    const std::lock_guard lock(mutex);
                    NotOptimized<void*> current_task = engine::current_task::impl::GetRawCurrentTaskContext();
                    NotOptimized<int> expected_tasks_cnt = tasks_cnt;
                    NotOptimized<const char*> current_task_name = tracing::Span::CurrentSpan().GetName().data();
                    auto& tasks_ref = tasks;
                    auto& threads_ref = threads;
                    MAKE_COREDUMP_AND_SWITCH_TO();
                    TEST_COMMAND(
                        "tasks_list_output = gdb.execute('utask list', to_string=True)\n"
                        "for i, (_, task) in enumerate(\n"
                        "   gdb.default_visualizer(gdb.parse_and_eval('tasks_ref')).children()\n"
                        "):\n"
                        "   task_ctx = task['pimpl_'].cast(\n"
                        "      gdb.lookup_type(f'" +
                            USERVER_NAMESPACE +
                            "engine::TaskBase::Impl')\n"
                            "   )['context']['px']\n"
                            "   if gdb.parse_and_eval('threads_ref') == 1:\n"
                            "      if int(task_ctx) == int(gdb.parse_and_eval('current_task')): state = 'running'\n"
                            "      else: state = '(suspended|queued)'\n"
                            "   else: state = '(running|suspended|queued)'\n"
                            "   assert_matches(f'{task_ctx}[RE_DQSP]+{state}[RE_DQSP]+task_{i}', tasks_list_output)\n"
                            "if gdb.parse_and_eval('threads_ref') != 1:\n"
                            "   assert_matches('(running.*){1,4}', tasks_list_output)\n",
                        test_in_coredump = True,
                    );
                    TEST_COMMAND(
                        "task_id = gdb.parse_and_eval('current_task')\n"
                        "expected_tasks_cnt = gdb.parse_and_eval('expected_tasks_cnt')\n"
                        "task_name = re.search('\"(.*)\"', str(gdb.parse_and_eval('current_task_name'))).group(1)\n"
                        "current_task_regex = f'^Task ID[RE_DQSP]+State[RE_DQSP]+Span "
                        "name[RE_DQNSP]+{task_id}[RE_DQSP]+running[RE_DQSP]+{task_name}[RE_DQSP]*$'\n"

                        "tasks_list_by_id = gdb.execute(f'utask list -i {task_id}', to_string=True)\n"
                        "assert_matches(current_task_regex, tasks_list_by_id)\n"

                        "tasks_list_by_name = gdb.execute(f'utask list -n ^{task_name}$', to_string=True)\n"
                        "assert_matches(current_task_regex, tasks_list_by_name)\n"

                        "tasks_list_by_backtrace = gdb.execute(f'utask list -b engine::WaitAllChecked', "
                        "to_string=True)\n"
                        "root_task_regex = f'^Task ID[RE_DQSP]+State[RE_DQSP]+Span "
                        "name[RE_DQNSP]+0x[0-9a-fA-F]+[RE_DQSP]+suspended[RE_DQSP]+span[RE_DQSP]*$'\n"
                        "assert_matches(root_task_regex, tasks_list_by_backtrace)\n"

                        "running_tasks = gdb.execute('utask list -s running', to_string=True)\n"
                        "inactive_tasks = gdb.execute('utask list -s suspended -s queued', to_string=True)\n"
                        "tasks_cnt = len(running_tasks.strip().split('\\n')[1:]) + "
                        "len(inactive_tasks.strip().split('\\n')[1:])\n"
                        "assert_matches(f'^{expected_tasks_cnt + 1}$', str(tasks_cnt))\n",
                        test_in_coredump = True,
                    );
                    cv.NotifyAll();
                    finished.store(true);
                    DoNotOptimize(current_task);
                    DoNotOptimize(expected_tasks_cnt);
                    DoNotOptimize(current_task_name);
                    DoNotOptimize(tasks_ref);
                    DoNotOptimize(threads_ref);
                } else {
                    std::unique_lock lock(mutex);
                    if (!finished.load()) {
                        (void)cv.Wait(lock);
                    }
                }
            }));
        }
        lock.unlock();
        engine::WaitAllChecked(tasks);
    });
}

__attribute__((noinline)) void BenchmarkHeavyService(size_t tasks_cnt, size_t threads_cnt, size_t memory_per_task) {
    engine::RunStandalone(threads_cnt, [&] {
        const struct RecursivePayload {
            void operator()(size_t index) const {
                std::vector<std::vector<int>> some_used_memory(1000, std::vector<int>(memory_per_task / 1000, 1));
                if (index == tasks_cnt) {
                    NotOptimized<size_t> tasks_cnt_not_optimized = tasks_cnt;
                    NotOptimized<size_t> threads_cnt_not_optimized = threads_cnt;
                    NotOptimized<size_t> memory_per_task_not_optimized = memory_per_task;
                    TEST_COMMAND(
                        "tasks_cnt = int(gdb.parse_and_eval('tasks_cnt_not_optimized'))\n"
                        "threads_cnt = int(gdb.parse_and_eval('threads_cnt_not_optimized'))\n"
                        "memory_per_task = int(gdb.parse_and_eval('memory_per_task_not_optimized'))\n"
                        "start_benchmark(tasks_cnt, threads_cnt, memory_per_task)\n"
                        "with measure_time('`utask list` (first call)'):\n"
                        "   gdb.execute('utask list', to_string=True)\n"
                        "with measure_time('`utask list` (second call)'):\n"
                        "   gdb.execute('utask list', to_string=True)\n"
                        "with measure_time('`utask apply all bt` (first call)'):\n"
                        "   gdb.execute('utask apply all bt', to_string=True)\n"
                        "with measure_time('`utask apply all bt` (second call)'):\n"
                        "   gdb.execute('utask apply all bt', to_string=True)\n"
                    );
                    DoNotOptimize(tasks_cnt_not_optimized);
                    DoNotOptimize(threads_cnt_not_optimized);
                    DoNotOptimize(memory_per_task_not_optimized);
                } else {
                    utils::Async("task_" + std::to_string(index + 1), &RecursivePayload::operator(), *this, index + 1)
                        .Wait();
                }
                DoNotOptimize(some_used_memory);
            }
            size_t tasks_cnt{};
            size_t threads_cnt{};
            size_t memory_per_task{};
        } payload{tasks_cnt, threads_cnt, memory_per_task};

        utils::Async("task_1", payload, 1).Wait();
    });
}

void RunTests() {
    TestNonCoroutineCtx();
    TestSingleCoroutine();
    TestSleepingCoroutine();
    TestSleepingCoroutine(true);
    TestMultipleCoroutines();
    TestMultipleCoroutines(100, 8);
    TestMultipleCoroutines(1000, 32);
}

void RunBenchmarks() {
    BenchmarkHeavyService(100, 8, 1'000);
    BenchmarkHeavyService(100, 8, 10'000'000);
    BenchmarkHeavyService(500, 32, 1'000'000);
    BenchmarkHeavyService(1000, 32, 100'000);
    BenchmarkHeavyService(2000, 32, 100'000);
}

USERVER_NAMESPACE_END

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view{argv[1]} == "--skip-test-commands") {
        return 0;
    }
    USERVER_NAMESPACE::RunTests();
    USERVER_NAMESPACE::RunBenchmarks();
}
