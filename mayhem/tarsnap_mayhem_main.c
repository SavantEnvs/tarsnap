/*
 * mayhem/tarsnap_mayhem_main.c — file-input wrapper around the real tarsnap CLI.
 *
 *   tarsnap-mayhem <mode> <input-file>
 *
 * Linked with every tarsnap object; tar/bsdtar.c's main() is renamed to
 * tarsnap_original_main (objcopy --redefine-sym, done by mayhem/build.sh), so
 * the fuzzed code runs in this process and is SanCov-instrumented.  Each mode
 * hands the input to tarsnap through a public command-line interface, all
 * offline (--dry-run / --print-stats need no server):
 *
 *   archive    tarsnap -c --dry-run -f x @<input>      bundled libarchive readers
 *   directory  <tmpdir>/directory = input; --print-stats  chunks_directory_read
 *   cache      <tmpdir>/directory = empty, <tmpdir>/cache = input;
 *              -c --dry-run --cachedir <tmpdir>          ccache_read
 *   config     <tmpdir>/directory = empty;
 *              --cachedir <tmpdir> --configfile <input> -c --dry-run
 *                                                        config-file parser
 *   exclude    tarsnap -c --dry-run -X <input>            exclusion patterns
 *
 * The cachedir modes need the input at a fixed file name, so they copy it into
 * a scratch directory $TMPDIR/tarsnap-mayhem-<pid> (default TMPDIR /tmp),
 * removed at exit.  A crash or timeout skips that, so before creating its own
 * directory each run first removes any tarsnap-mayhem-<pid> left by a process
 * that no longer exists: leftovers are bounded by the live processes.
 *
 * Config mode passes --cachedir <tmpdir> on the command line.  tarsnap applies
 * command-line options before --configfile and silently ignores a config-file
 * option that is already set (tar/bsdtar.c, "optset:"), so a fuzzed
 * "cachedir <path>" line is still parsed but cannot make tarsnap build_dir()
 * or chdir() anywhere outside the scratch directory.
 * Nothing is kept between runs; the process runs one input.
 */
#define _XOPEN_SOURCE 700
#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <signal.h>
#include <sys/stat.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int tarsnap_original_main(int, char **);

#ifndef TARSNAP_SRC
#define TARSNAP_SRC "/mayhem"
#endif
#define KEYFILE TARSNAP_SRC "/tests/fake.keys"
#define TREE TARSNAP_SRC "/tests/sample-backup"

static char tmpdir[PATH_MAX];

static void rm_tree(const char *);

static int
rm_one(const char *p, const struct stat *sb, int flag, struct FTW *ftw)
{

	(void)sb; (void)flag; (void)ftw;
	return (remove(p) ? 0 : 0);
}

static void
cleanup(void)
{

	/* The temp dir holds only files tarsnap and this wrapper created. */
	if (tmpdir[0] != '\0')
		rm_tree(tmpdir);
}

static int
copy_file(const char *from, const char *to)
{
	FILE *in, *out;
	char buf[65536];
	size_t n;

	if ((in = fopen(from, "rb")) == NULL)
		return (-1);
	if ((out = fopen(to, "wb")) == NULL) {
		fclose(in);
		return (-1);
	}
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
		if (fwrite(buf, 1, n, out) != n)
			break;
	fclose(in);
	return (fclose(out) ? -1 : 0);
}

static int
write_bytes(const char *to, const void *p, size_t len)
{
	FILE *out;

	if ((out = fopen(to, "wb")) == NULL)
		return (-1);
	if (len && fwrite(p, 1, len, out) != len) {
		fclose(out);
		return (-1);
	}
	return (fclose(out) ? -1 : 0);
}

#define TMPPREFIX "tarsnap-mayhem-"

static void
rm_tree(const char *dir)
{

	nftw(dir, rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

/* Remove scratch dirs left by dead processes (a crash or kill skips atexit). */
static void
sweep_stale(const char *t)
{
	char path[PATH_MAX];
	struct dirent *de;
	DIR *d;
	char *end;
	long pid;

	if ((d = opendir(t)) == NULL)
		return;
	while ((de = readdir(d)) != NULL) {
		if (strncmp(de->d_name, TMPPREFIX, strlen(TMPPREFIX)) != 0)
			continue;
		errno = 0;
		pid = strtol(de->d_name + strlen(TMPPREFIX), &end, 10);
		if (errno || *end != '\0' || pid <= 0)
			continue;
		if (pid != (long)getpid() &&
		    !(kill((pid_t)pid, 0) == -1 && errno == ESRCH))
			continue;
		snprintf(path, sizeof(path), "%s/%s", t, de->d_name);
		rm_tree(path);
	}
	closedir(d);
}

static void
make_tmpdir(void)
{
	const char *t = getenv("TMPDIR");

	if (t == NULL || *t == '\0')
		t = "/tmp";
	sweep_stale(t);
	snprintf(tmpdir, sizeof(tmpdir), "%s/" TMPPREFIX "%ld", t,
	    (long)getpid());
	if (mkdir(tmpdir, 0700)) {
		perror(tmpdir);
		exit(2);
	}
	atexit(cleanup);
}

static void
stage(const char *input, const char *name)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/%s", tmpdir, name);
	if (copy_file(input, path)) {
		perror(path);
		exit(2);
	}
}

int
main(int argc, char **argv)
{
	static char atarg[PATH_MAX + 1];
	static const unsigned char empty_dir[24];	/* chunkstats, 0 chunks */
	char path[PATH_MAX];
	const char *mode, *input;

	if (argc != 3) {
		fprintf(stderr, "usage: %s archive|directory|cache|config|exclude"
		    " <input>\n", argv[0]);
		return (2);
	}
	mode = argv[1];
	/* tarsnap chdir()s (cachedir, -C), so hand it an absolute path. */
	if ((input = realpath(argv[2], NULL)) == NULL) {
		perror(argv[2]);
		return (2);
	}

	if (strcmp(mode, "archive") == 0) {
		char *av[] = { "tarsnap", "--no-default-config", "--keyfile",
		    KEYFILE, "-c", "--dry-run", "-f", "x", atarg, NULL };

		snprintf(atarg, sizeof(atarg), "@%s", input);
		return (tarsnap_original_main(9, av));
	} else if (strcmp(mode, "directory") == 0) {
		char *av[] = { "tarsnap", "--no-default-config", "--keyfile",
		    KEYFILE, "--cachedir", tmpdir, "--print-stats", NULL };

		make_tmpdir();
		stage(input, "directory");
		return (tarsnap_original_main(7, av));
	} else if (strcmp(mode, "cache") == 0) {
		char *av[] = { "tarsnap", "--no-default-config", "--keyfile",
		    KEYFILE, "--cachedir", tmpdir, "-c", "--dry-run", "-f", "x",
		    TREE, NULL };

		make_tmpdir();
		snprintf(path, sizeof(path), "%s/directory", tmpdir);
		if (write_bytes(path, empty_dir, sizeof(empty_dir))) {
			perror(path);
			return (2);
		}
		stage(input, "cache");
		return (tarsnap_original_main(11, av));
	} else if (strcmp(mode, "config") == 0) {
		/* --cachedir first: the config file cannot redirect it. */
		char *av[] = { "tarsnap", "--no-default-config", "--keyfile",
		    KEYFILE, "--cachedir", tmpdir, "--configfile",
		    (char *)input, "-c", "--dry-run", "-f", "x", TREE, NULL };

		make_tmpdir();
		snprintf(path, sizeof(path), "%s/directory", tmpdir);
		if (write_bytes(path, empty_dir, sizeof(empty_dir))) {
			perror(path);
			return (2);
		}
		return (tarsnap_original_main(13, av));
	} else if (strcmp(mode, "exclude") == 0) {
		char *av[] = { "tarsnap", "--no-default-config", "--keyfile",
		    KEYFILE, "-c", "--dry-run", "-f", "x", "-C", TREE,
		    "-X", (char *)input, ".", NULL };

		return (tarsnap_original_main(13, av));
	}
	fprintf(stderr, "unknown mode %s\n", mode);
	return (2);
}
