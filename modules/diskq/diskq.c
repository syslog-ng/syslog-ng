/*
 * Copyright (c) 2002-2016 Balabit
 * Copyright (c) 2016 Viktor Juhasz <viktor.juhasz@balabit.com>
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

#include <math.h>
#include <errno.h>
#include <unistd.h>

#include "diskq.h"
#include "diskq-config.h"
#include "diskq-global-metrics.h"

#include "apphook.h"
#include "driver.h"
#include "messages.h"
#include "logqueue-disk.h"
#include "logqueue-disk-reliable.h"
#include "logqueue-disk-non-reliable.h"
#include "persist-state.h"

#define DISKQ_PLUGIN_NAME "diskq"

struct _DiskQDestPlugin
{
  LogDriverPlugin super;
  DiskQueueOptions options;
};

static gboolean
log_queue_disk_is_file_in_directory(const gchar *file, const gchar *directory)
{
  gchar *basedir = g_path_get_dirname(file);
  const gboolean result = (0 == strcmp(basedir, directory));

  g_free(basedir);
  return result;
}

static LogQueue *
_create_disk_queue(DiskQDestPlugin *self, const gchar *filename, const gchar *persist_name, gint stats_level,
                   StatsClusterKeyBuilder *driver_sck_builder, StatsClusterKeyBuilder *queue_sck_builder)
{
  if (self->options.reliable)
    return log_queue_disk_reliable_new(&self->options, filename, persist_name, stats_level, driver_sck_builder,
                                       queue_sck_builder);

  return log_queue_disk_non_reliable_new(&self->options, filename, persist_name, stats_level, driver_sck_builder,
                                         queue_sck_builder);
}

static void
_warn_if_dir_changed(const gchar *qfile_name, const gchar *dir)
{
  if (!log_queue_disk_is_file_in_directory(qfile_name, dir))
    {
      msg_warning("The disk buffer directory has changed in the configuration, but the disk queue file cannot be moved",
                  evt_tag_str("qfile", qfile_name),
                  evt_tag_str("dir", dir));
    }
}

static LogQueue *
_create_and_start_disk_queue_with_filename_from_persist(DiskQDestPlugin *self, const gchar *persist_qfile_name,
                                                        const gchar *persist_name, gint stats_level,
                                                        StatsClusterKeyBuilder *driver_sck_builder,
                                                        StatsClusterKeyBuilder *queue_sck_builder)
{
  if (!persist_qfile_name)
    return FALSE;

  _warn_if_dir_changed(persist_qfile_name, self->options.dir);

  LogQueue *queue = _create_disk_queue(self, persist_qfile_name, persist_name, stats_level, driver_sck_builder,
                                       queue_sck_builder);
  if (log_queue_disk_start(queue))
    return queue;

  log_queue_unref(queue);

  gchar *new_qfile_name = qdisk_get_next_filename(self->options.dir, self->options.reliable);
  if (!new_qfile_name)
    return NULL;

  queue = _create_disk_queue(self, persist_qfile_name, persist_name, stats_level, driver_sck_builder, queue_sck_builder);
  if (log_queue_disk_start(queue))
    {
      msg_error("Error opening disk-queue file, a new one started",
                evt_tag_str("old_filename", persist_qfile_name),
                evt_tag_str("new_filename", log_queue_disk_get_filename(queue)));
      g_free(new_qfile_name);
      return queue;
    }

  msg_error("Error initializing log queue");

  log_queue_unref(queue);
  g_free(new_qfile_name);
  return NULL;
}

static LogQueue *
_create_and_start_disk_queue_with_new_filename(DiskQDestPlugin *self, const gchar *new_qfile_name,
                                               const gchar *persist_name, gint stats_level,
                                               StatsClusterKeyBuilder *driver_sck_builder,
                                               StatsClusterKeyBuilder *queue_sck_builder)
{
  if (!new_qfile_name)
    return NULL;

  LogQueue *queue = _create_disk_queue(self, new_qfile_name, persist_name, stats_level, driver_sck_builder,
                                       queue_sck_builder);
  if (log_queue_disk_start(queue))
    return queue;

  msg_error("Error initializing log queue");

  log_queue_unref(queue);
  return NULL;
}

/* A disk-buffer file must belong to a single queue, but the persist file can have the same filename for others:
 *   - the name of a missing or removed file is free to be used again, while its old entry can still be looked up
 *   - earlier versions could save the same filename for several queues
 *
 * The queue that has the file keeps it, the others have to start a new one when they are acquired.
 *
 * file_claims maps the filenames to their claims, a persist name has one file at most. It is filled from the persist
 * state once, and it is used only from the main thread. A driver can move a persist entry to another name later, so
 * the recorded names may be outdated until a queue takes the file. A taken file is refused for the others even if its
 * queue has left it for a new one, as it can still have the messages of that queue. */
typedef struct _FileClaim
{
  GPtrArray *persist_names;
  gboolean taken;
} FileClaim;

static GHashTable *file_claims;

static void
_file_claim_free(FileClaim *self)
{
  g_ptr_array_unref(self->persist_names);
  g_free(self);
}

static gboolean
_file_claim_has_persist_name(FileClaim *self, const gchar *persist_name)
{
  for (guint i = 0; i < self->persist_names->len; i++)
    {
      if (strcmp(g_ptr_array_index(self->persist_names, i), persist_name) == 0)
        return TRUE;
    }
  return FALSE;
}

static void
_free_file_claims(gint type, gpointer user_data)
{
  if (file_claims)
    g_hash_table_destroy(file_claims);
  file_claims = NULL;
}

static FileClaim *
_add_file_claim(const gchar *filename, const gchar *persist_name)
{
  FileClaim *claim = g_hash_table_lookup(file_claims, filename);
  if (!claim)
    {
      claim = g_new0(FileClaim, 1);
      claim->persist_names = g_ptr_array_new_with_free_func(g_free);
      g_hash_table_insert(file_claims, g_strdup(filename), claim);
    }
  g_ptr_array_add(claim->persist_names, g_strdup(persist_name));
  return claim;
}

static void
_load_file_claim(gchar *persist_name, gint entry_size, gpointer entry, gpointer user_data)
{
  guint32 len;

  /* any kind of entry can be here, strings are stored as a big-endian length and the characters */
  if (entry_size <= (gint) sizeof(len))
    return;
  memcpy(&len, entry, sizeof(len));
  len = GUINT32_FROM_BE(len);
  if (len == 0 || len > entry_size - sizeof(len))
    return;

  gchar *filename = g_strndup((const gchar *) entry + sizeof(len), len);
  gchar *basename = g_path_get_basename(filename);
  if (qdisk_is_file_a_disk_buffer_file(basename))
    _add_file_claim(filename, persist_name);
  g_free(basename);
  g_free(filename);
}

static void
_ensure_file_claims(PersistState *state)
{
  if (file_claims)
    return;

  /* called immediately if we are after a shutdown, so it has to be before creating the table */
  register_application_hook(AH_SHUTDOWN, _free_file_claims, NULL, AHM_RUN_ONCE);

  file_claims = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify) _file_claim_free);
  persist_state_foreach_entry(state, _load_file_claim, NULL);
}

static gboolean
_is_file_taken_by_another_queue(const gchar *filename, const gchar *persist_name)
{
  FileClaim *claim = g_hash_table_lookup(file_claims, filename);

  return claim && claim->taken && !_file_claim_has_persist_name(claim, persist_name);
}

static void
_remove_file_claim(const gchar *filename, const gchar *persist_name)
{
  FileClaim *claim = g_hash_table_lookup(file_claims, filename);

  for (guint i = 0; claim && i < claim->persist_names->len; i++)
    {
      if (strcmp(g_ptr_array_index(claim->persist_names, i), persist_name) == 0)
        {
          g_ptr_array_remove_index(claim->persist_names, i);
          return;
        }
    }
}

static void
_take_file(PersistState *state, const gchar *filename, const gchar *persist_name, const gchar *previous_filename)
{
  gboolean is_new_file = g_strcmp0(filename, previous_filename) != 0;
  if (is_new_file && previous_filename)
    _remove_file_claim(previous_filename, persist_name);

  FileClaim *claim = g_hash_table_lookup(file_claims, filename);

  /* without its own claim, the entry of this queue was moved here from one of the recorded names */
  gboolean is_shared_file = !is_new_file && claim && _file_claim_has_persist_name(claim, persist_name);

  for (guint i = 0; claim && i < claim->persist_names->len; i++)
    {
      const gchar *other_persist_name = g_ptr_array_index(claim->persist_names, i);
      if (strcmp(other_persist_name, persist_name) == 0)
        continue;

      if (is_shared_file)
        msg_warning("The same disk-buffer file was recorded for two destinations, only one of them keeps it. "
                    "Messages in the file may belong to the other one",
                    evt_tag_str("filename", filename),
                    evt_tag_str("kept_by", persist_name),
                    evt_tag_str("dropped_from", other_persist_name));
      persist_state_remove_entry(state, other_persist_name);
    }

  g_hash_table_remove(file_claims, filename);
  _add_file_claim(filename, persist_name)->taken = TRUE;
}

static LogQueue *
_acquire_queue(LogDestDriver *dd, const gchar *persist_name, gint stats_level,
               StatsClusterKeyBuilder *driver_sck_builder, StatsClusterKeyBuilder *queue_sck_builder)
{
  DiskQDestPlugin *self = log_driver_get_plugin(&dd->super, DiskQDestPlugin, DISKQ_PLUGIN_NAME);
  GlobalConfig *cfg = log_pipe_get_config(&dd->super.super);
  LogQueue *queue;
  gchar *persist_qfile_name, *new_qfile_name = NULL;

  if (persist_name)
    log_queue_unref(cfg_persist_config_fetch(cfg, persist_name));

  _ensure_file_claims(cfg->state);

  persist_qfile_name = persist_state_lookup_string(cfg->state, persist_name, NULL, NULL);
  if (persist_qfile_name && _is_file_taken_by_another_queue(persist_qfile_name, persist_name))
    {
      /* the lookup marked the entry as in use, it must not be saved if we cannot start a new file */
      persist_state_remove_entry(cfg->state, persist_name);
      g_free(persist_qfile_name);
      persist_qfile_name = NULL;
    }

  queue = _create_and_start_disk_queue_with_filename_from_persist(
            self, persist_qfile_name, persist_name, stats_level, driver_sck_builder, queue_sck_builder);
  if (queue)
    goto exit;

  new_qfile_name = qdisk_get_next_filename(self->options.dir, self->options.reliable);
  queue = _create_and_start_disk_queue_with_new_filename(self, new_qfile_name, persist_name, stats_level,
                                                         driver_sck_builder, queue_sck_builder);

exit:
  if (queue)
    {
      log_queue_set_throttle(queue, dd->throttle);

      const gchar *qfile_name = log_queue_disk_get_filename(queue);
      diskq_global_metrics_file_acquired(qfile_name);
      if (persist_name && qfile_name)
        {
          persist_state_alloc_string(cfg->state, persist_name, qfile_name, -1);
          _take_file(cfg->state, qfile_name, persist_name, persist_qfile_name);
        }
    }

  g_free(persist_qfile_name);
  g_free(new_qfile_name);

  return queue;
}

static gboolean
_is_remove_if_empty_enabled(LogQueue *queue)
{
  LogQueueDisk *disk_queue = (LogQueueDisk *) queue;

  return qdisk_get_options(disk_queue->qdisk)->remove_if_empty;
}

static gboolean
_discard_empty_queue_file(GlobalConfig *cfg, LogQueue *queue, const gchar *filename)
{
  g_assert(filename);

  if (unlink(filename) < 0 && errno != ENOENT)
    {
      msg_error("Failed to remove empty disk-buffer file",
                evt_tag_str("filename", filename),
                evt_tag_error(EVT_TAG_OSERROR));
      return FALSE;
    }

  if (queue->persist_name && cfg && cfg->state)
    persist_state_remove_entry(cfg->state, queue->persist_name);

  msg_debug("Removed empty disk-buffer file",
            evt_tag_str("filename", filename));

  return TRUE;
}

void
_release_queue(LogDestDriver *dd, LogQueue *queue)
{
  GlobalConfig *cfg = log_pipe_get_config(&dd->super.super);
  gboolean persistent;

  log_queue_disk_stop(queue, &persistent);

  const gchar *filename = log_queue_disk_get_filename(queue);
  diskq_global_metrics_file_released(filename);

  if (!persistent && _is_remove_if_empty_enabled(queue))
    {
      /* the file and its persist entry have to go together: an entry naming a
       * deleted file lets this destination reattach to a filename that another
       * queue has been given in the meantime */
      if (_discard_empty_queue_file(cfg, queue, filename))
        {
          log_queue_unref(queue);
          return;
        }
    }

  if (queue->persist_name)
    {
      /* abandoning the queue here, as its counters
       *    - are already maintained in stop, all data at this point are flushed, the queues are emptied
       *    - might be altered again later on (e.g. during diskq state restoration)
       */
      log_queue_mark_as_abandoned(queue);

      cfg_persist_config_add(cfg, queue->persist_name, queue, (GDestroyNotify) log_queue_unref);
    }
  else
    {
      log_queue_unref(queue);
    }
}

static gboolean
_is_truncate_size_ratio_set_explicitly(DiskQDestPlugin *self, LogDestDriver *dd)
{
  GlobalConfig *cfg = log_pipe_get_config(&dd->super.super);
  return fabs(self->options.truncate_size_ratio - (-1)) >= DBL_EPSILON
         || disk_queue_config_is_truncate_size_ratio_set_explicitly(cfg);
}

static gboolean
_is_prealloc_set_explicitly(DiskQDestPlugin *self, LogDestDriver *dd)
{
  GlobalConfig *cfg = log_pipe_get_config(&dd->super.super);
  return self->options.prealloc != -1 || disk_queue_config_is_prealloc_set_explicitly(cfg);
}

static gboolean
_set_truncate_size_ratio_and_prealloc(DiskQDestPlugin *self, LogDestDriver *dd)
{
  GlobalConfig *cfg = log_pipe_get_config(&dd->super.super);

  gdouble truncate_size_ratio = self->options.truncate_size_ratio;
  if (truncate_size_ratio < 0)
    {
      if (cfg_is_config_version_older(cfg, VERSION_VALUE_3_33))
        {
          msg_warning_once("WARNING: the truncation of the disk-buffer files is changed starting with "
                           VERSION_3_33 ". You are using an older config version and your config does not "
                           "set the truncate-size-ratio() option. We will not use the new truncating logic "
                           "with this config for compatibility.");
          /* Handle it as truncate-size-ratio(0) was set explicitly by the user. */
          disk_queue_options_set_truncate_size_ratio(&self->options, 0);
          truncate_size_ratio = 0;
        }
      else
        {
          truncate_size_ratio = disk_queue_config_get_truncate_size_ratio(cfg);
        }
    }

  gboolean prealloc = self->options.prealloc;
  if (prealloc < 0)
    {
      prealloc = disk_queue_config_get_prealloc(cfg);
    }

  if (!(prealloc && truncate_size_ratio < 1))
    {
      self->options.truncate_size_ratio = truncate_size_ratio;
      self->options.prealloc = prealloc;
      return TRUE;
    }

  if (_is_truncate_size_ratio_set_explicitly(self, dd) && _is_prealloc_set_explicitly(self, dd))
    {
      msg_error("Cannot enable preallocation and truncation at the same time. "
                "Please disable either the truncation (truncate-size-ratio(1)) or the preallocation (prealloc(no))",
                log_pipe_location_tag(&dd->super.super));
      return FALSE;
    }

  if (_is_truncate_size_ratio_set_explicitly(self, dd))
    {
      msg_warning("Cannot enable preallocation and truncation at the same time. "
                  "Preallocation disabled",
                  log_pipe_location_tag(&dd->super.super));
      self->options.truncate_size_ratio = truncate_size_ratio;
      self->options.prealloc = FALSE;
      return TRUE;
    }

  if (_is_prealloc_set_explicitly(self, dd))
    {
      msg_warning("Cannot enable preallocation and truncation at the same time. "
                  "Truncation disabled",
                  log_pipe_location_tag(&dd->super.super));
      self->options.truncate_size_ratio = 1;
      self->options.prealloc = prealloc;
      return TRUE;
    }

  /*
   * This means that our hard coded default values enabled preallocation and truncation at the same time,
   * which is a coding error.
   */
  g_assert_not_reached();
}

static gboolean
_attach(LogDriverPlugin *s, LogDriver *d)
{
  DiskQDestPlugin *self = (DiskQDestPlugin *) s;
  LogDestDriver *dd = (LogDestDriver *) d;
  GlobalConfig *cfg = log_pipe_get_config(&d->super);

  if (self->options.capacity_bytes < MIN_CAPACITY_BYTES && self->options.capacity_bytes > 0)
    {
      msg_warning("The value of 'capacity_bytes()' is too low, setting to the smallest acceptable value",
                  evt_tag_long("min_space", MIN_CAPACITY_BYTES),
                  log_pipe_location_tag(&dd->super.super));
      self->options.capacity_bytes = MIN_CAPACITY_BYTES;
    }

  if (self->options.flow_control_window_size < 0)
    self->options.flow_control_window_size = dd->log_fifo_size;
  if (self->options.flow_control_window_size < 0)
    self->options.flow_control_window_size = cfg->log_fifo_size;
  if (self->options.front_cache_size < 0)
    self->options.front_cache_size = 1000;

  if (!_set_truncate_size_ratio_and_prealloc(self, dd))
    return FALSE;

  dd->acquire_queue = _acquire_queue;
  dd->release_queue = _release_queue;
  return TRUE;
}

static void
_free(LogDriverPlugin *s)
{
  DiskQDestPlugin *self = (DiskQDestPlugin *)s;
  disk_queue_options_destroy(&self->options);
  log_driver_plugin_free_method(s);
}

DiskQueueOptions *diskq_get_options(DiskQDestPlugin *self)
{
  return &self->options;
}

DiskQDestPlugin *
diskq_dest_plugin_new(void)
{
  DiskQDestPlugin *self = g_new0(DiskQDestPlugin, 1);

  log_driver_plugin_init_instance(&self->super, DISKQ_PLUGIN_NAME);
  disk_queue_options_set_default_options(&self->options);
  self->super.attach = _attach;
  self->super.free_fn = _free;
  return self;
}
