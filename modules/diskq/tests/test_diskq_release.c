/*
 * Copyright (c) 2026 One Identity LLC.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * As an additional exemption you are allowed to compile & link against the
 * OpenSSL libraries as published by the OpenSSL project. See the file
 * COPYING for details.
 *
 */

#include <criterion/criterion.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

#include "libtest/queue_utils_lib.h"
#include "libtest/grab-logging.h"

#include "diskq.h"
#include "diskq-global-metrics.h"
#include "logqueue-disk.h"
#include "logqueue-disk-reliable.h"
#include "apphook.h"
#include "persist-state.h"

#define PERSIST_FILE "test_diskq_release.persist"
#define QUEUE_PERSIST_NAME "test_diskq_release_queue"

static gchar *base_dir;
static gchar *workspace_dir;

static void
setup(void)
{
  app_startup();

  base_dir = g_get_current_dir();
  workspace_dir = NULL;

  configuration = cfg_new_snippet();
  configuration->stats_options.level = STATS_LEVEL1;
  diskq_global_metrics_init();
}

/* the queue file, the persist file and the dirlock all land in the workspace,
 * and distcheck fails on anything left in the build directory */
static void
_leave_workspace(void)
{
  cr_assert_eq(g_chdir(base_dir), 0, "failed to return to the build directory: %s", base_dir);

  if (!workspace_dir)
    return;

  GDir *dir = g_dir_open(workspace_dir, 0, NULL);
  cr_assert_not_null(dir, "failed to open the workspace: %s", workspace_dir);

  const gchar *entry;
  while ((entry = g_dir_read_name(dir)))
    {
      gchar *path = g_build_filename(workspace_dir, entry, NULL);
      cr_assert_eq(g_unlink(path), 0, "failed to remove a file left in the workspace: %s", path);
      g_free(path);
    }
  g_dir_close(dir);

  cr_assert_eq(g_rmdir(workspace_dir), 0, "failed to remove the workspace: %s", workspace_dir);

  g_free(workspace_dir);
  workspace_dir = NULL;
}

static void
teardown(void)
{
  if (configuration->state)
    persist_state_cancel(configuration->state);
  cfg_free(configuration);
  app_shutdown();

  _leave_workspace();
  g_free(base_dir);
}

TestSuite(diskq_release, .init = setup, .fini = teardown);

/* tests share the working directory of the binary, so each one needs its own
 * persist file and spool dir to survive a parallel run. the workspace is
 * created relative to the build directory rather than to the current one, so
 * that the suite does not nest its workspaces when Criterion runs without
 * forking and the process keeps the previous test's directory */
static void
_enter_workspace(const gchar *name)
{
  workspace_dir = g_build_filename(base_dir, name, NULL);

  cr_assert_eq(g_mkdir_with_parents(workspace_dir, 0700), 0, "failed to create the workspace: %s", workspace_dir);
  cr_assert_eq(g_chdir(workspace_dir), 0, "failed to enter the workspace: %s", workspace_dir);

  configuration->state = persist_state_new(PERSIST_FILE);
  cr_assert(persist_state_start(configuration->state), "failed to start the persist state");
  cr_assert(cfg_init(configuration), "failed to initialize the configuration");
}

static LogDestDriver *
_dummy_dd_new(gboolean reliable, gint front_cache_size, gboolean remove_if_empty)
{
  LogDestDriver *self = g_new0(LogDestDriver, 1);
  log_dest_driver_init_instance(self, configuration);

  DiskQDestPlugin *plugin = diskq_dest_plugin_new();
  DiskQueueOptions *options = diskq_get_options(plugin);
  disk_queue_options_capacity_bytes_set(options, MIN_CAPACITY_BYTES);
  disk_queue_options_reliable_set(options, reliable);
  disk_queue_options_front_cache_size_set(options, front_cache_size);
  disk_queue_options_set_dir(options, ".");
  disk_queue_options_set_remove_if_empty(options, remove_if_empty);
  cr_assert(log_driver_add_plugin(&self->super, (LogDriverPlugin *) plugin));
  cr_assert(log_pipe_init(&self->super.super));

  return self;
}

static void
_dummy_dd_free(LogDestDriver *self)
{
  cr_assert(log_pipe_deinit(&self->super.super));
  log_pipe_unref(&self->super.super);
}

static gboolean
_file_exists(const gchar *filename)
{
  struct stat st;
  return stat(filename, &st) == 0;
}

static gchar *
_persist_entry_value(void)
{
  gsize length = 0;
  guint8 version = 0;
  return persist_state_lookup_string(configuration->state, QUEUE_PERSIST_NAME, &length, &version);
}

/* removing an entry only clears its in_use flag and a lookup would set it
 * again, so the entry is only observable as gone after a commit and reload */
static gboolean
_entry_survives_a_reload(void)
{
  cr_assert(persist_state_commit(configuration->state), "failed to commit the persist state");
  persist_state_free(configuration->state);

  configuration->state = persist_state_new(PERSIST_FILE);
  cr_assert(persist_state_start(configuration->state), "failed to reload the persist state");

  gsize size = 0;
  guint8 version = 0;

  return persist_state_lookup_entry(configuration->state, QUEUE_PERSIST_NAME, &size, &version) != 0;
}

/* acquire a queue, optionally feed it, release it, report what became of its file */
static void
_acquire_feed_release(gboolean reliable, gint front_cache_size, gint messages, gboolean remove_if_empty,
                      gchar **filename, gboolean *file_survived, gboolean *entry_survived)
{
  LogDestDriver *driver = _dummy_dd_new(reliable, front_cache_size, remove_if_empty);

  /* releasing consumes two references: ours and the one on the driver's list */
  LogQueue *queue = log_queue_ref(log_dest_driver_acquire_queue(driver, QUEUE_PERSIST_NAME, STATS_LEVEL0, NULL, NULL));
  cr_assert_not_null(queue, "failed to acquire a disk-buffer queue");

  *filename = g_strdup(log_queue_disk_get_filename(queue));
  cr_assert(_file_exists(*filename), "the queue file was not created: %s", *filename);

  gchar *recorded = _persist_entry_value();
  cr_assert_not_null(recorded, "acquiring the queue recorded no persist entry");
  cr_assert_str_eq(recorded, *filename, "the persist entry names a different file than the queue uses");
  g_free(recorded);

  if (messages > 0)
    feed_some_messages(queue, messages);

  log_dest_driver_release_queue(driver, queue);

  *file_survived = _file_exists(*filename);

  _dummy_dd_free(driver);

  *entry_survived = _entry_survives_a_reload();
}

Test(diskq_release, test_empty_reliable_queue_file_is_removed_with_its_persist_entry)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("empty_reliable");
  _acquire_feed_release(TRUE, 0, 0, TRUE, &filename, &file_survived, &entry_survived);

  cr_assert_not(file_survived, "an empty reliable queue file was left behind: %s", filename);
  cr_assert_not(entry_survived, "the persist entry outlived the file it names");

  g_free(filename);
}

/* the option is opt-in, so without it an empty file is kept exactly as before */
Test(diskq_release, test_empty_queue_file_is_kept_without_remove_if_empty)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("empty_without_remove_if_empty");
  _acquire_feed_release(TRUE, 0, 0, FALSE, &filename, &file_survived, &entry_survived);

  cr_assert(file_survived, "an empty queue file was removed without remove-if-empty(yes): %s", filename);
  cr_assert(entry_survived, "the persist entry was dropped without remove-if-empty(yes)");

  g_free(filename);
}

Test(diskq_release, test_reliable_queue_file_holding_a_message_is_kept)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("reliable_with_message");
  _acquire_feed_release(TRUE, 0, 1, TRUE, &filename, &file_survived, &entry_survived);

  cr_assert(file_survived, "a reliable queue file holding a message was removed: %s", filename);
  cr_assert(entry_survived, "the persist entry for a kept file was dropped");

  g_free(filename);
}

Test(diskq_release, test_empty_non_reliable_queue_file_is_removed_with_its_persist_entry)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("empty_non_reliable");
  _acquire_feed_release(FALSE, 0, 0, TRUE, &filename, &file_survived, &entry_survived);

  cr_assert_not(file_survived, "an empty non-reliable queue file was left behind: %s", filename);
  cr_assert_not(entry_survived, "the persist entry outlived the file it names");

  g_free(filename);
}

Test(diskq_release, test_non_reliable_queue_file_holding_a_message_is_kept)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("non_reliable_with_message");
  _acquire_feed_release(FALSE, 0, 1, TRUE, &filename, &file_survived, &entry_survived);

  cr_assert(file_survived, "a non-reliable queue file holding a message was removed: %s", filename);
  cr_assert(entry_survived, "the persist entry for a kept file was dropped");

  g_free(filename);
}

/* the message is in the front cache, not in the qdisk part, so the qdisk length
 * is zero while the file is not empty. stopping serializes the cache into the
 * file, and the count that decides has to include it */
Test(diskq_release, test_non_reliable_queue_file_holding_only_a_front_cached_message_is_kept)
{
  gchar *filename = NULL;
  gboolean file_survived, entry_survived;

  _enter_workspace("non_reliable_front_cache");
  _acquire_feed_release(FALSE, 16, 1, TRUE, &filename, &file_survived, &entry_survived);

  cr_assert(file_survived,
            "a non-reliable queue file holding a front-cached message was removed: %s", filename);
  cr_assert(entry_survived, "the persist entry for a kept file was dropped");

  g_free(filename);
}

static LogQueue *
_acquire(LogDestDriver *driver, const gchar *persist_name)
{
  LogQueue *queue = log_dest_driver_acquire_queue(driver, persist_name, STATS_LEVEL0, NULL, NULL);
  cr_assert_not_null(queue, "failed to acquire a disk-buffer queue for %s", persist_name);
  return queue;
}

static gchar *
_acquire_and_release(const gchar *persist_name, gint messages, gboolean remove_if_empty)
{
  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, remove_if_empty);
  LogQueue *queue = _acquire(driver, persist_name);
  gchar *filename = g_strdup(log_queue_disk_get_filename(queue));
  if (messages > 0)
    feed_some_messages(queue, messages);
  _dummy_dd_free(driver);

  return filename;
}

static void
_assert_queue(LogQueue *queue, const gchar *persist_name, const gchar *filename, gint messages)
{
  cr_assert_str_eq(log_queue_disk_get_filename(queue), filename, "%s uses an unexpected file: %s",
                   persist_name, log_queue_disk_get_filename(queue));
  cr_assert_eq(log_queue_get_length(queue), messages, "%s has %" G_GINT64_FORMAT " messages instead of %d",
               persist_name, log_queue_get_length(queue), messages);

  gchar *recorded = persist_state_lookup_string(configuration->state, persist_name, NULL, NULL);
  cr_assert_str_eq(recorded, filename, "the persist entry of %s names a different file: %s", persist_name, recorded);
  g_free(recorded);
}

/* the persist state has to be committed before, then its file follows every change */
static gboolean
_is_entry_saved(const gchar *persist_name)
{
  PersistState *saved = persist_state_new(PERSIST_FILE);
  cr_assert(persist_state_start(saved), "failed to load the saved persist state");
  gboolean result = persist_state_entry_exists(saved, persist_name);
  persist_state_cancel(saved);
  persist_state_free(saved);

  return result;
}

/* the file of "old" is gone but its persist entry is not, so "new" is given the same filename */
Test(diskq_release, test_queue_does_not_attach_to_a_file_given_to_another_queue)
{
  _enter_workspace("missing_file");

  gchar *filename = _acquire_and_release("old", 0, FALSE);
  cr_assert_eq(g_unlink(filename), 0);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  LogQueue *new_queue = _acquire(driver, "new");
  LogQueue *old_queue = _acquire(driver, "old");

  _assert_queue(new_queue, "new", filename, 0);
  _assert_queue(old_queue, "old", "./syslog-ng-00001.rqf", 0);

  _dummy_dd_free(driver);
  g_free(filename);
}

/* the empty file of "first" is removed and "second" is given its filename while "first" is not configured */
Test(diskq_release, test_returning_queue_does_not_take_over_a_reused_file)
{
  _enter_workspace("reused_file");

  gchar *filename = _acquire_and_release("first", 0, TRUE);
  cr_assert_not(_file_exists(filename));
  g_free(_acquire_and_release("second", 1, TRUE));
  cr_assert(persist_state_commit(configuration->state));
  cr_assert_not(_is_entry_saved("first"));
  cr_assert(_is_entry_saved("second"));

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, TRUE);
  LogQueue *first = _acquire(driver, "first");
  LogQueue *second = _acquire(driver, "second");

  _assert_queue(first, "first", "./syslog-ng-00001.rqf", 0);
  _assert_queue(second, "second", filename, 1);

  _dummy_dd_free(driver);
  g_free(filename);
}

/* an earlier version saved the same filename for two queues */
Test(diskq_release, test_duplicate_persist_entries_are_separated)
{
  _enter_workspace("duplicate_entries");

  const gchar *filename = "./syslog-ng-00000.rqf";
  persist_state_alloc_string(configuration->state, "first", filename, -1);
  persist_state_alloc_string(configuration->state, "second", filename, -1);
  g_free(_acquire_and_release("first", 1, FALSE));

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  LogQueue *first = _acquire(driver, "first");
  LogQueue *second = _acquire(driver, "second");

  _assert_queue(first, "first", filename, 1);
  _assert_queue(second, "second", "./syslog-ng-00001.rqf", 0);

  _dummy_dd_free(driver);
}

/* same as above, but the two queues are never active at the same time before the last step */
Test(diskq_release, test_duplicate_persist_entries_are_separated_when_only_one_queue_is_active)
{
  _enter_workspace("duplicate_entries_one_active");

  const gchar *filename = "./syslog-ng-00000.rqf";
  persist_state_alloc_string(configuration->state, "first", filename, -1);
  persist_state_alloc_string(configuration->state, "second", filename, -1);
  g_free(_acquire_and_release("second", 1, FALSE));
  cr_assert(persist_state_commit(configuration->state));
  cr_assert_not(_is_entry_saved("first"));
  cr_assert(_is_entry_saved("second"));

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  LogQueue *first = _acquire(driver, "first");
  LogQueue *second = _acquire(driver, "second");

  _assert_queue(first, "first", "./syslog-ng-00001.rqf", 0);
  _assert_queue(second, "second", filename, 1);

  _dummy_dd_free(driver);
}

/* "second" has lost the file and cannot start a new one, the old filename must not be saved for it again */
Test(diskq_release, test_lost_file_is_not_saved_again_when_the_queue_cannot_be_started)
{
  _enter_workspace("failed_acquire");

  persist_state_alloc_string(configuration->state, "first", "./syslog-ng-00000.rqf", -1);
  persist_state_alloc_string(configuration->state, "second", "./syslog-ng-00000.rqf", -1);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  _acquire(driver, "first");

  DiskQDestPlugin *plugin = log_driver_get_plugin(&driver->super, DiskQDestPlugin, "diskq");
  disk_queue_options_set_dir(diskq_get_options(plugin), "/dev/null/not-a-dir");
  cr_assert_null(log_dest_driver_acquire_queue(driver, "second", STATS_LEVEL0, NULL, NULL));

  cr_assert(persist_state_commit(configuration->state));
  cr_assert(_is_entry_saved("first"));
  cr_assert_not(_is_entry_saved("second"));

  _dummy_dd_free(driver);
}

/* the file of "first" was removed and its name was used by "second" since, but now it is a new file */
Test(diskq_release, test_no_shared_file_warning_for_a_new_file_with_a_reused_name)
{
  _enter_workspace("reused_name");

  gchar *first_filename = _acquire_and_release("first", 0, TRUE);
  gchar *second_filename = _acquire_and_release("second", 0, TRUE);
  cr_assert_str_eq(first_filename, second_filename);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, TRUE);
  start_grabbing_messages();
  LogQueue *queue = _acquire(driver, "first");
  stop_grabbing_messages();

  _assert_queue(queue, "first", first_filename, 0);
  cr_expect_not(find_grabbed_message("recorded for two destinations"), "false warning about a shared file");
  reset_grabbed_messages();

  _dummy_dd_free(driver);
  g_free(first_filename);
  g_free(second_filename);
}

/* the file and the persist entry of a queue from a previous run, not known by the disk-buffer module yet */
static void
_create_file_from_previous_run(const gchar *persist_name, const gchar *filename, gint messages)
{
  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_reliable_set(&options, TRUE);

  LogQueue *queue = log_queue_disk_reliable_new(&options, filename, persist_name, STATS_LEVEL0, NULL, NULL);
  cr_assert(log_queue_disk_start(queue));
  feed_some_messages(queue, messages);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);

  persist_state_alloc_string(configuration->state, persist_name, filename, -1);
}

static void
_assert_acquired_without_shared_file_warning(LogDestDriver *driver, const gchar *persist_name, const gchar *filename,
                                             gint messages)
{
  start_grabbing_messages();
  LogQueue *queue = _acquire(driver, persist_name);
  stop_grabbing_messages();

  _assert_queue(queue, persist_name, filename, messages);
  cr_expect_not(find_grabbed_message("recorded for two destinations"), "false warning about a shared file");
  reset_grabbed_messages();
}

/* some drivers move the persist entry of their queue to its current name when they are initialized */
Test(diskq_release, test_queue_keeps_its_file_when_its_persist_entry_was_moved)
{
  _enter_workspace("moved_entry");

  const gchar *filename = "./syslog-ng-00000.rqf";
  _create_file_from_previous_run("legacy", filename, 5);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  cr_assert(persist_state_move_entry(configuration->state, "legacy", "current"));
  _assert_acquired_without_shared_file_warning(driver, "current", filename, 5);

  _dummy_dd_free(driver);
}

Test(diskq_release, test_queue_keeps_its_file_when_its_persist_entry_was_moved_after_another_queue_started)
{
  _enter_workspace("moved_entry_after_start");

  const gchar *filename = "./syslog-ng-00000.rqf";
  _create_file_from_previous_run("legacy", filename, 5);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  _assert_queue(_acquire(driver, "other"), "other", "./syslog-ng-00001.rqf", 0);
  cr_assert(persist_state_move_entry(configuration->state, "legacy", "current"));
  _assert_acquired_without_shared_file_warning(driver, "current", filename, 5);

  _dummy_dd_free(driver);
}

Test(diskq_release, test_moved_persist_entry_does_not_take_over_a_file_in_use)
{
  _enter_workspace("moved_entry_file_in_use");

  const gchar *filename = "./syslog-ng-00000.rqf";
  _create_file_from_previous_run("legacy", filename, 5);
  persist_state_alloc_string(configuration->state, "other", filename, -1);

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  LogQueue *other = _acquire(driver, "other");
  cr_assert(persist_state_move_entry(configuration->state, "legacy", "current"));
  LogQueue *current = _acquire(driver, "current");

  _assert_queue(other, "other", filename, 5);
  _assert_queue(current, "current", "./syslog-ng-00001.rqf", 0);

  _dummy_dd_free(driver);
}

Test(diskq_release, test_queue_gets_its_own_file_back_after_release)
{
  _enter_workspace("own_file");

  gchar *filename = _acquire_and_release(QUEUE_PERSIST_NAME, 1, FALSE);
  g_free(_acquire_and_release("other", 0, FALSE));

  LogDestDriver *driver = _dummy_dd_new(TRUE, 0, FALSE);
  _assert_queue(_acquire(driver, QUEUE_PERSIST_NAME), QUEUE_PERSIST_NAME, filename, 1);

  _dummy_dd_free(driver);
  g_free(filename);
}
