/*
	Our tests for the process information stream (OpenInfo), the stream
	used by the shell's `sysinfo` program.

	This file is #included by validate_api.c (just above TEST_SUITE(all_tests, ...)),
	so it can use everything defined there: BOOT_TEST, ASSERT, sleep_thread, fibo, ...
	Run with:   ./validate_api -c 1,4 -t 0 sysinfo_tests
*/


static int info_sleeper(int argl, void* args) { sleep_thread(1); return 0; }
static int info_quick(int argl, void* args) { return 5; }


/*
	Wait until process pid has become a zombie (exited, but not yet waited for).
	- Looks at the process list again and again, letting other threads run in between.
	- Fails the test if it does not happen within 1000 tries.
*/
static void wait_until_zombie(Pid_t pid)
{
	for (int tries = 0; tries < 1000; tries++) {
		Fid_t f = OpenInfo();
		procinfo info;
		int zombie = 0;

		while (Read(f, (char*) &info, sizeof(info)) == sizeof(info))
			if (info.pid == pid && !info.alive)
				zombie = 1;
		Close(f);

		if (zombie)
			return;
		sleep_thread(0);   /* let the child run */
	}
	ASSERT(0 && "the child never became a zombie");
}


BOOT_TEST(test_sysinfo_lists_processes,
	"OpenInfo returns one record per used PCB: init, an alive child and a zombie child")
{
	Pid_t alive_child = Exec(info_sleeper, 4, "abcd");
	Pid_t zombie_child = Exec(info_quick, 0, NULL);
	ASSERT(alive_child != NOPROC && zombie_child != NOPROC);
	wait_until_zombie(zombie_child);   /* no WaitChild yet, so it stays a zombie */

	Fid_t f = OpenInfo();
	ASSERT(f != NOFILE);

	procinfo info;
	int saw_init = 0, saw_alive = 0, saw_zombie = 0, records = 0;
	while (Read(f, (char*) &info, sizeof(info)) == sizeof(info)) {
		records++;
		if (info.pid == GetPid()) {
			ASSERT(info.ppid == NOPROC);          /* init has no parent */
			saw_init = 1;
		}
		if (info.pid == alive_child) {
			ASSERT(info.alive && info.ppid == GetPid());
			ASSERT(info.thread_count == 1);
			ASSERT(info.main_task == info_sleeper);
			ASSERT(info.argl == 4 && memcmp(info.args, "abcd", 4) == 0);
			saw_alive = 1;
		}
		if (info.pid == zombie_child) {
			ASSERT(!info.alive && info.thread_count == 0);
			saw_zombie = 1;
		}
	}
	ASSERT(saw_init && saw_alive && saw_zombie && records >= 3);

	/* end of data stays end of data */
	ASSERT(Read(f, (char*) &info, sizeof(info)) == 0);
	ASSERT(Close(f) == 0);

	WaitChild(alive_child, NULL);
	WaitChild(zombie_child, NULL);
	return 0;
}


/* The test and the child process share these (all tinyos programs share memory) */
static Mutex tc_mx = MUTEX_INIT;
static CondVar tc_cv = COND_INIT;
static int tc_threads_ready;     /* set by the child: its 3 threads exist */
static int tc_test_done;         /* set by the test: it has looked, threads may exit */

static int tc_helper(int argl, void* args)
{
	/* Stay alive until the test has read the process list */
	Mutex_Lock(&tc_mx);
	while (!tc_test_done)
		Cond_Wait(&tc_mx, &tc_cv);
	Mutex_Unlock(&tc_mx);
	return 0;
}

static int three_threads(int argl, void* args)
{
	/* main + 2 more threads */
	Tid_t t1 = CreateThread(tc_helper, 0, NULL);
	Tid_t t2 = CreateThread(tc_helper, 0, NULL);

	Mutex_Lock(&tc_mx);
	tc_threads_ready = 1;
	Cond_Broadcast(&tc_cv);
	Mutex_Unlock(&tc_mx);

	ThreadJoin(t1, NULL);
	ThreadJoin(t2, NULL);
	return 0;
}

BOOT_TEST(test_sysinfo_counts_threads,
	"thread_count shows all the threads of a multithreaded process")
{
	tc_threads_ready = 0;
	tc_test_done = 0;

	Pid_t child = Exec(three_threads, 0, NULL);
	ASSERT(child != NOPROC);

	/* Wait until the child has created its threads */
	Mutex_Lock(&tc_mx);
	while (!tc_threads_ready)
		Cond_Wait(&tc_mx, &tc_cv);
	Mutex_Unlock(&tc_mx);

	Fid_t f = OpenInfo();
	ASSERT(f != NOFILE);

	procinfo info;
	int found = 0;
	while (Read(f, (char*) &info, sizeof(info)) == sizeof(info)) {
		if (info.pid == child) {
			ASSERT(info.alive);
			ASSERT(info.thread_count == 3);
			found = 1;
		}
	}
	ASSERT(found);
	ASSERT(Close(f) == 0);

	/* Let the child's threads finish */
	Mutex_Lock(&tc_mx);
	tc_test_done = 1;
	Cond_Broadcast(&tc_cv);
	Mutex_Unlock(&tc_mx);

	WaitChild(child, NULL);
	return 0;
}


BOOT_TEST(test_sysinfo_streams_are_independent,
	"Two info streams open at once each start from the beginning and keep their own place")
{
	Fid_t f1 = OpenInfo();
	Fid_t f2 = OpenInfo();
	ASSERT(f1 != NOFILE && f2 != NOFILE);

	procinfo a, b;
	ASSERT(Read(f1, (char*) &a, sizeof(a)) == sizeof(a));
	ASSERT(Read(f1, (char*) &a, sizeof(a)) == sizeof(a));   /* f1 is on its 2nd record */
	ASSERT(Read(f2, (char*) &b, sizeof(b)) == sizeof(b));   /* f2 is on its 1st */
	ASSERT(b.pid == 0);                                      /* the first used PCB */
	ASSERT(a.pid > b.pid);

	ASSERT(Close(f1) == 0);
	ASSERT(Close(f2) == 0);
	return 0;
}


BOOT_TEST(test_sysinfo_no_leftover_args,
	"A record's args contain only its own process's arguments, never the previous record's")
{
	/* Two neighbours in the process table: a long argument list, then a short one */
	Pid_t long_args = Exec(info_sleeper, 20, "XXXXXXXXXXXXXXXXXXXX");
	Pid_t short_args = Exec(info_sleeper, 2, "bb");
	ASSERT(long_args != NOPROC && short_args != NOPROC);

	Fid_t f = OpenInfo();
	ASSERT(f != NOFILE);

	procinfo info;
	int found = 0;
	while (Read(f, (char*) &info, sizeof(info)) == sizeof(info)) {
		if (info.pid == short_args) {
			ASSERT(info.argl == 2 && memcmp(info.args, "bb", 2) == 0);
			for (int i = 2; i < PROCINFO_MAX_ARGS_SIZE; i++)
				ASSERT(info.args[i] == 0);      /* nothing left over from long_args */
			found = 1;
		}
	}
	ASSERT(found);
	ASSERT(Close(f) == 0);

	WaitChild(long_args, NULL);
	WaitChild(short_args, NULL);
	return 0;
}


BOOT_TEST(test_sysinfo_is_read_only_and_respects_size,
	"Write on an info stream fails, and Read never writes more than the size asked")
{
	Fid_t f = OpenInfo();
	ASSERT(f != NOFILE);
	ASSERT(Write(f, "x", 1) == -1);

	/* A small buffer with guard bytes after it: none of them may change */
	char area[4 + 16];
	memset(area, '#', sizeof(area));
	ASSERT(Read(f, area, 4) == 4);
	for (int i = 4; i < (int) sizeof(area); i++)
		ASSERT(area[i] == '#');

	ASSERT(Close(f) == 0);
	return 0;
}


BOOT_TEST(test_sysinfo_fails_on_exhausted_fid,
	"OpenInfo returns NOFILE when the process has no free fids")
{
	for (uint i = 0; i < MAX_FILEID; i++)
		ASSERT(OpenInfo() != NOFILE);
	ASSERT(OpenInfo() == NOFILE);
	return 0;
}


TEST_SUITE(sysinfo_tests,
	"Tests for the process information stream (OpenInfo), used by sysinfo."
	)
{
	&test_sysinfo_lists_processes,
	&test_sysinfo_counts_threads,
	&test_sysinfo_streams_are_independent,
	&test_sysinfo_no_leftover_args,
	&test_sysinfo_is_read_only_and_respects_size,
	&test_sysinfo_fails_on_exhausted_fid,
	NULL
};
