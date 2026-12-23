#include <stdarg.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>
#include <array>
#include <type_traits>

#if defined(__linux__)
#include <dlfcn.h>
#endif

#include <exiv2/exiv2.hpp>
#include <glib/gstdio.h>

extern "C"
{
#include <cmocka.h>
}

#include "testdb.h"

#include "common/conf.h"
#include "common/file_location.h"
#include "common/image.h"
#include "common/datetime.h"
#include "common/variables.h"
#include "database/database.h"
#include "database/image_repository.h"
#include "database/tag_repository.h"
#include "darktable.h"
#include "metadata/exif.h"
#include "metadata/metadata.h"
#include "metadata/notify.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

extern "C" gboolean dt_test_exif_start_transaction(void);
extern "C" gboolean dt_test_exif_release_transaction(void);
extern "C" void dt_test_exif_rollback_transaction(void);
extern "C" void dt_test_exif_unix_to_img(dt_image_t *img, const time_t *datetime);
extern "C" dt_exif_read_result_t dt_test_exif_read_persisted(dt_image_t *img, const char *path);
extern "C" dt_exif_read_result_t dt_test_exif_read_persisted_with_tags(dt_image_t *img, const char *path,
                                                                          gboolean *tags_changed);
extern "C" bool dt_test_exif_apply_xmp_persistence(dt_image_t *img, Exiv2::XmpData &xmpData,
                                                      int version, bool replace_existing, bool *tags_changed,
                                                      bool *partial);

#define dt_database_start_transaction_debug dt_test_exif_start_transaction
#define dt_database_release_transaction_debug dt_test_exif_release_transaction
#define dt_database_rollback_transaction dt_test_exif_rollback_transaction
#define dt_datetime_unix_to_img dt_test_exif_unix_to_img
#define dt_exif_set_exiv2_taglist dt_test_exif_set_exiv2_taglist
#define dt_exif_get_exiv2_taglist dt_test_exif_get_exiv2_taglist
#define dt_remove_exif_keys dt_test_remove_exif_keys
#define dt_exif_decode_xmp_data dt_test_exif_decode_xmp_data
#define dt_exif_apply_xmp_persistence dt_test_exif_apply_xmp_persistence
#define dt_exif_read_exif_tag dt_test_exif_read_exif_tag
#define dt_exif_read_usercrop dt_test_exif_read_usercrop
#define dt_exif_img_check_additional_tags dt_test_exif_img_check_additional_tags
#define dt_exif_read_from_blob dt_test_exif_read_from_blob
#define dt_exif_get_thumbnail dt_test_exif_get_thumbnail
#define dt_exif_read dt_test_exif_read
#define dt_exif_read_persisted_with_tags dt_test_exif_read_persisted_with_tags
#define dt_exif_read_persisted dt_test_exif_read_persisted
#define dt_exif_write_blob dt_test_exif_write_blob
#define dt_exif_get_color_space dt_test_exif_get_color_space
#define dt_exif_get_datetime_taken dt_test_exif_get_datetime_taken
#define dt_exif_init dt_test_exif_init
#define dt_exif_cleanup dt_test_exif_cleanup

#include "../../src/metadata/exif.cc"

#ifndef DT_DEBUG_TRACE_WRAPPER_RESULT_NO_ARGS
#error "DT_DEBUG_TRACE_WRAPPER_RESULT_NO_ARGS must be defined"
#endif

#undef dt_database_start_transaction_debug
#undef dt_database_release_transaction_debug
#undef dt_database_rollback_transaction
#undef dt_datetime_unix_to_img

enum class dt_test_exif_transaction_outcome_t
{
  DT_TEST_EXIF_TRANSACTION_DELEGATE,
  DT_TEST_EXIF_TRANSACTION_FAIL
};

enum class dt_test_exif_transaction_event_t
{
  TRANSACTION_BEGUN,
  WRITER_REPOSITORY_CALL_STARTED,
  COORDINATOR_CLEANUP_COMPLETE,
  WRITER_REPOSITORY_CALL_COMPLETED
};

struct dt_test_exif_transaction_t
{
  dt_test_exif_transaction_outcome_t start_outcome;
  dt_test_exif_transaction_outcome_t release_outcome;
  int start_calls;
  int release_calls;
  int rollback_calls;
  int commit_failure_rollback_calls;
};

struct dt_test_exif_fixture_t
{
  char *user_config_dir;
  char *user_cache_dir;
  char *config_path;
  char *path;
  int32_t image_id;
  int32_t film_id;
  dt_test_exif_transaction_t transaction;
  int notification_calls;
  dt_exif_read_result_t persisted_read_result;
  GMutex coordination_mutex;
  GCond coordination_condition;
  gboolean reader_reached_datetime;
  gboolean writer_may_write;
  gboolean writer_repository_call_started;
  gboolean writer_finished;
  gboolean coordinate_transaction;
  std::array<dt_test_exif_transaction_event_t, 4> transaction_events;
  int transaction_event_count;
  const char *unlink_after_datetime_path;
  char *rawspeed_datadir;
};

/** Share the serial CMocka fixture with the C-linkage injection and GLib thread callbacks. */
static dt_test_exif_fixture_t &test_context()
{
  static dt_test_exif_fixture_t fixture = {};
  return fixture;
}

#if defined(__linux__)
using dt_test_exif_sqlite3_exec_t = int (*)(sqlite3 *, const char *, sqlite3_callback, void *, char **);

int sqlite3_exec(sqlite3 *db, const char *sql, sqlite3_callback callback, void *data, char **error) // NOSONAR
{
  static const dt_test_exif_sqlite3_exec_t real_sqlite3_exec = []
  {
    dt_test_exif_sqlite3_exec_t resolved = nullptr;
    void *symbol = dlsym(RTLD_NEXT, "sqlite3_exec");
    static_assert(sizeof(resolved) == sizeof(symbol));
    memcpy(&resolved, &symbol, sizeof(resolved)); // NOSONAR
    return resolved;
  }();
  auto &fixture = test_context();
  if(!strcmp(sql, "COMMIT TRANSACTION")
     && fixture.transaction.release_outcome == dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL)
    return SQLITE_ERROR;
  if(!strcmp(sql, "ROLLBACK TRANSACTION")
     && fixture.transaction.release_outcome == dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL)
    fixture.transaction.commit_failure_rollback_calls++;
  return real_sqlite3_exec(db, sql, callback, data, error);
}
#endif

enum class dt_test_exif_debug_trace_event_t
{
  LOG,
  CALL
};

struct dt_test_exif_debug_trace_t
{
  std::array<dt_test_exif_debug_trace_event_t, 2> events;
  int event_count;
  int call_count;
};

static dt_test_exif_debug_trace_t &debug_trace_context()
{
  static dt_test_exif_debug_trace_t context = {};
  return context;
}

extern "C" void dt_test_exif_debug_trace_log(const dt_debug_thread_t thread, const char *const format)
{
  auto &context = debug_trace_context();
  assert_int_equal(thread, DT_DEBUG_SQL);
  assert_string_equal(format, "[debug_trace] %s is called from %s at %s:%d\n");
  assert_true(context.event_count < 2);
  context.events[context.event_count++] = dt_test_exif_debug_trace_event_t::LOG;
}

static int debug_trace_integer_result()
{
  auto &context = debug_trace_context();
  assert_true(context.event_count < 2);
  context.events[context.event_count++] = dt_test_exif_debug_trace_event_t::CALL;
  context.call_count++;
  return 42;
}

#define dt_vprint(thread, format, ...) dt_test_exif_debug_trace_log((thread), (format))
static_assert(
    std::is_same_v<decltype(DT_DEBUG_TRACE_WRAPPER_RESULT_NO_ARGS(DT_DEBUG_SQL, debug_trace_integer_result)), int>);
static void test_no_argument_integer_result_is_logged_then_called_once()
{
  auto &context = debug_trace_context();
  context.event_count = 0;
  context.call_count = 0;

  assert_int_equal(DT_DEBUG_TRACE_WRAPPER_RESULT_NO_ARGS(DT_DEBUG_SQL, debug_trace_integer_result), 42);
  assert_int_equal(context.call_count, 1);
  assert_int_equal(context.event_count, 2);
  assert_true(context.events[0] == dt_test_exif_debug_trace_event_t::LOG);
  assert_true(context.events[1] == dt_test_exif_debug_trace_event_t::CALL);
}
#undef dt_vprint

template<void (*test)(), typename State>
static void run_cmocka_test(State)
{
  test();
}

template<int (*fixture)(), typename State>
static int run_cmocka_fixture(State)
{
  return fixture();
}

static const char *const jpeg_base64 =
    "/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAP//////////////////////////////////////////"
    "//////////////////////////////////////2wBDAf//////////////////////////////////////////"
    "//////////////////////////////////////wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAA"
    "AAAAX/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIQAxAAAAH/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oA"
    "CAEAAgEFAqf/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAEDAQE/Aaf/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oA"
    "CAECAQE/Aaf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oACAEBAAY/Aqf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oA"
    "CAEBAAE/IX//2gAMAwEAAgADAAAAEP/EABQRAQAAAAAAAAAAAAAAAAAAABD/2gAIAQMBAT8QH//EABQRAQAAAAAA"
    "AAAAAAAAAAAAABD/2gAIAQIBAT8QH//EABQQAQAAAAAAAAAAAAAAAAAAABD/2gAIAQEAAT8QH//Z";

static void count_notification(void)
{
  test_context().notification_calls++;
}

static void write_keyword_fixture(const char *path)
{
  gsize jpeg_size = 0;
  g_autofree guchar *jpeg = g_base64_decode(jpeg_base64, &jpeg_size);
  assert_non_null(jpeg);
  assert_true(g_file_set_contents(path, (const gchar *)jpeg, jpeg_size, nullptr));

  std::unique_ptr<Exiv2::Image> image(Exiv2::ImageFactory::open(path));
  assert_non_null(image.get());
  image->readMetadata();
  image->exifData()["Exif.Image.Make"] = "AnselFixture";
  image->exifData()["Exif.Image.Model"] = "Scratch";
  image->exifData()["Exif.Photo.DateTimeOriginal"] = "2012:03:04 05:06:07";
  image->xmpData()["Xmp.dc.subject"] = "contract-keyword";
  image->writeMetadata();
}

extern "C" gboolean dt_test_exif_start_transaction(void)
{
  auto &fixture = test_context();
  fixture.transaction.start_calls++;
  if(fixture.transaction.start_outcome == dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL)
    return FALSE;
  if(const gboolean started = dt_database_start_transaction_debug(); !started) return FALSE;
  if(fixture.coordinate_transaction)
  {
    g_mutex_lock(&fixture.coordination_mutex);
    fixture.transaction_events[fixture.transaction_event_count++]
        = dt_test_exif_transaction_event_t::TRANSACTION_BEGUN;
    fixture.writer_may_write = TRUE;
    g_cond_broadcast(&fixture.coordination_condition);
    while(!fixture.writer_repository_call_started)
      g_cond_wait(&fixture.coordination_condition, &fixture.coordination_mutex);
    g_mutex_unlock(&fixture.coordination_mutex);
  }
  return TRUE;
}

extern "C" gboolean dt_test_exif_release_transaction(void)
{
  auto &fixture = test_context();
  fixture.transaction.release_calls++;
#if defined(__linux__)
  const gboolean released = dt_database_release_transaction_debug();
#else
  gboolean released = FALSE;
  if(fixture.transaction.release_outcome == dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL)
  {
    fixture.transaction.commit_failure_rollback_calls++;
    dt_database_rollback_transaction();
  }
  else
    released = dt_database_release_transaction_debug();
#endif
  if(fixture.coordinate_transaction)
  {
    g_mutex_lock(&fixture.coordination_mutex);
    fixture.transaction_events[fixture.transaction_event_count++]
        = dt_test_exif_transaction_event_t::COORDINATOR_CLEANUP_COMPLETE;
    g_cond_broadcast(&fixture.coordination_condition);
    g_mutex_unlock(&fixture.coordination_mutex);
  }
  return released;
}

extern "C" void dt_test_exif_rollback_transaction(void)
{
  test_context().transaction.rollback_calls++;
  dt_database_rollback_transaction();
  auto &fixture = test_context();
  if(fixture.coordinate_transaction)
  {
    g_mutex_lock(&fixture.coordination_mutex);
    fixture.transaction_events[fixture.transaction_event_count++]
        = dt_test_exif_transaction_event_t::COORDINATOR_CLEANUP_COMPLETE;
    g_cond_broadcast(&fixture.coordination_condition);
    g_mutex_unlock(&fixture.coordination_mutex);
  }
}

extern "C" void dt_test_exif_unix_to_img(dt_image_t *img, const time_t *datetime)
{
  auto &fixture = test_context();
  dt_datetime_unix_to_img(img, datetime);
  if(!IS_NULL_PTR(fixture.unlink_after_datetime_path))
  {
    g_remove(fixture.unlink_after_datetime_path);
    fixture.unlink_after_datetime_path = nullptr;
  }
  g_mutex_lock(&fixture.coordination_mutex);
  fixture.reader_reached_datetime = TRUE;
  g_cond_broadcast(&fixture.coordination_condition);
  g_mutex_unlock(&fixture.coordination_mutex);
}

static gpointer write_unrelated_image(gpointer user_data)
{
  auto &fixture = test_context();
  const auto iteration = GPOINTER_TO_INT(user_data);
  g_mutex_lock(&fixture.coordination_mutex);
  while(!fixture.writer_may_write) g_cond_wait(&fixture.coordination_condition, &fixture.coordination_mutex);
  fixture.writer_repository_call_started = TRUE;
  fixture.transaction_events[fixture.transaction_event_count++]
      = dt_test_exif_transaction_event_t::WRITER_REPOSITORY_CALL_STARTED;
  g_cond_broadcast(&fixture.coordination_condition);
  g_mutex_unlock(&fixture.coordination_mutex);

  char *filename = g_strdup_printf("unrelated-%d.jpg", iteration);
  assert_true(dt_image_repository_insert_import(fixture.film_id, filename, DT_IMAGE_LDR, 0));
  dt_free(filename);

  g_mutex_lock(&fixture.coordination_mutex);
  fixture.writer_finished = TRUE;
  fixture.transaction_events[fixture.transaction_event_count++]
      = dt_test_exif_transaction_event_t::WRITER_REPOSITORY_CALL_COMPLETED;
  g_cond_broadcast(&fixture.coordination_condition);
  g_mutex_unlock(&fixture.coordination_mutex);
  return nullptr;
}

static gpointer read_scratch_image(gpointer user_data)
{
  auto *image = (dt_image_t *)user_data;
  assert_int_equal(dt_test_exif_read(image, test_context().path), DT_EXIF_READ_OK);
  return nullptr;
}

static gpointer read_persisted_image(gpointer user_data)
{
  auto *image = (dt_image_t *)user_data;
  test_context().persisted_read_result = dt_test_exif_read_persisted(image, test_context().path);
  return nullptr;
}

static int setup_fixture()
{
  auto &fixture = test_context();
  int fd = -1;
  int32_t film_id = -1;

  if(IS_NULL_PTR(dt_datetime_origin())) dt_datetime_init();
  fixture.transaction.start_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_DELEGATE;
  fixture.transaction.release_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_DELEGATE;
  fixture.transaction.start_calls = 0;
  fixture.transaction.release_calls = 0;
  fixture.transaction.rollback_calls = 0;
  fixture.transaction.commit_failure_rollback_calls = 0;
  fixture.notification_calls = 0;
  fixture.persisted_read_result = DT_EXIF_READ_ERROR;
  fixture.coordinate_transaction = FALSE;
  fixture.transaction_event_count = 0;
  fixture.reader_reached_datetime = FALSE;
  fixture.writer_may_write = FALSE;
  fixture.writer_repository_call_started = FALSE;
  fixture.writer_finished = FALSE;
  fixture.unlink_after_datetime_path = nullptr;
  g_mutex_init(&fixture.coordination_mutex);
  g_cond_init(&fixture.coordination_condition);
  fixture.user_config_dir = nullptr;
  fixture.user_cache_dir = nullptr;
  fixture.user_config_dir = g_dir_make_tmp("ansel-test-exif-config-XXXXXX", nullptr);
  if(IS_NULL_PTR(fixture.user_config_dir)) return -1;
  dt_loc_init_user_config_dir(fixture.user_config_dir);
  fixture.user_cache_dir = g_dir_make_tmp("ansel-test-exif-cache-XXXXXX", nullptr);
  if(IS_NULL_PTR(fixture.user_cache_dir)) goto cleanup_location;
  dt_loc_init_user_cache_dir(fixture.user_cache_dir);
  if(testdb_setup(nullptr)) goto cleanup_location;

  fixture.config_path = nullptr;
  fd = g_file_open_tmp("ansel-test-exif-contract-XXXXXX.rc", &fixture.config_path, nullptr);
  if(fd < 0) goto cleanup_database;
  g_close(fd, nullptr);
  g_remove(fixture.config_path);

  darktable.conf = g_try_new0(dt_conf_t, 1);
  if(IS_NULL_PTR(darktable.conf)) goto cleanup_config;
  dt_conf_init(darktable.conf, fixture.config_path, nullptr);
  dt_conf_set_string("write_sidecar_files", "FALSE");
  {
    const std::array imported_keys = {
      DT_METADATA_XMP_DC_CREATOR,
      DT_METADATA_XMP_DC_DESCRIPTION,
      DT_METADATA_XMP_DC_RIGHTS,
    };
    for(const dt_metadata_t key : imported_keys)
    {
      const char *name = dt_metadata_get_name(key);
      char *setting = g_strdup_printf("plugins/lighttable/metadata/%s_flag", name);
      dt_conf_set_int(setting, DT_METADATA_FLAG_IMPORTED);
      dt_free(setting);
    }
  }
  dt_image_xmp_mode_refresh_from_conf();
  dt_exif_init();
  fixture.path = nullptr;
  fd = g_file_open_tmp("ansel-test-exif-contract-XXXXXX.jpg", &fixture.path, nullptr);
  if(fd < 0) goto cleanup_exif;
  g_close(fd, nullptr);
  write_keyword_fixture(fixture.path);

  film_id = testdb_make_film("/testdb/exif-contract");
  fixture.film_id = film_id;
  fixture.image_id = testdb_make_image(film_id, "embedded.jpg");
  if(fixture.image_id <= 0) goto cleanup_file;
  dt_metadata_set_tags_changed_handler(count_notification);
  return 0;

cleanup_file:
  g_remove(fixture.path);
  dt_free(fixture.path);
  fixture.path = nullptr;
cleanup_exif:
  dt_exif_cleanup();
  dt_conf_cleanup(darktable.conf);
  dt_free(darktable.conf);
  darktable.conf = nullptr;
cleanup_config:
  g_remove(fixture.config_path);
  dt_free(fixture.config_path);
  fixture.config_path = nullptr;
cleanup_database:
  testdb_teardown(nullptr);
cleanup_location:
  if(!IS_NULL_PTR(fixture.user_cache_dir)) g_rmdir(fixture.user_cache_dir);
  dt_free(fixture.user_cache_dir);
  fixture.user_cache_dir = nullptr;
  g_rmdir(fixture.user_config_dir);
  dt_free(fixture.user_config_dir);
  fixture.user_config_dir = nullptr;
  return -1;
}

static int teardown_fixture()
{
  auto &fixture = test_context();
  dt_metadata_set_tags_changed_handler(nullptr);
  g_cond_clear(&fixture.coordination_condition);
  g_mutex_clear(&fixture.coordination_mutex);
  dt_exif_cleanup();
  dt_conf_cleanup(darktable.conf);
  dt_free(darktable.conf);
  darktable.conf = nullptr;
  g_remove(fixture.config_path);
  dt_free(fixture.config_path);
  fixture.config_path = nullptr;
  g_remove(fixture.path);
  dt_free(fixture.path);
  fixture.path = nullptr;
  const int result = testdb_teardown(nullptr);
  g_rmdir(fixture.user_cache_dir);
  dt_free(fixture.user_cache_dir);
  fixture.user_cache_dir = nullptr;
  g_rmdir(fixture.user_config_dir);
  dt_free(fixture.user_config_dir);
  fixture.user_config_dir = nullptr;
  return result;
}

static dt_image_t persisted_image(void)
{
  dt_image_t image;
  dt_image_init(&image);
  image.id = test_context().image_id;
  return image;
}

static void write_persisted_fixture_metadata(const char *subject)
{
  std::unique_ptr<Exiv2::Image> image(Exiv2::ImageFactory::open(test_context().path));
  assert_non_null(image.get());
  image->readMetadata();
  image->exifData()["Exif.Image.Artist"] = "Ansel Author";
  image->exifData()["Exif.Image.ImageDescription"] = "Ansel Description";
  image->exifData()["Exif.Image.Copyright"] = "Ansel Copyright";
  image->xmpData()["Xmp.dc.subject"] = subject;
  image->writeMetadata();
}

static int count_tag_attachment(void *count, int, char **, char **)
{
  (*(int *)count)++;
  return 0;
}

static void assert_isolated_transaction_events()
{ // NOSONAR
  auto &fixture = test_context();
  assert_int_equal(fixture.transaction_event_count, 4);
  assert_true(fixture.transaction_events[0] == dt_test_exif_transaction_event_t::TRANSACTION_BEGUN);
  assert_true(fixture.transaction_events[1] == dt_test_exif_transaction_event_t::WRITER_REPOSITORY_CALL_STARTED);
  assert_true(fixture.transaction_events[2] == dt_test_exif_transaction_event_t::COORDINATOR_CLEANUP_COMPLETE);
  assert_true(fixture.transaction_events[3] == dt_test_exif_transaction_event_t::WRITER_REPOSITORY_CALL_COMPLETED);
}

static void assert_failed_isolated_read(const dt_image_t *image, const dt_image_t *original, const int iteration)
{
  auto &fixture = test_context();
  GList *creator = dt_metadata_get(image->id, "Xmp.dc.creator", nullptr);
  GList *description = dt_metadata_get(image->id, "Xmp.dc.description", nullptr);
  GList *rights = dt_metadata_get(image->id, "Xmp.dc.rights", nullptr);
  assert_int_equal(image->id, original->id);
  assert_string_equal(image->exif_maker, "AnselFixture");
  assert_string_equal(image->exif_model, "Scratch");
  assert_int_equal(fixture.persisted_read_result, DT_EXIF_READ_PERSIST_ERROR);
  assert_null(creator);
  assert_null(description);
  assert_null(rights);
  assert_int_equal(dt_tag_repository_find_by_name("persisted-keyword"), 0);
  assert_isolated_transaction_events();
  char *filename = g_strdup_printf("unrelated-%d.jpg", iteration);
  assert_true(dt_image_repository_find_by_film_and_filename(fixture.film_id, filename) > UNKNOWN_IMAGE);
  dt_free(filename);
}

static void test_persisted_read_rolls_back_begin_failure()
{
  auto &fixture = test_context();
  dt_image_t image = persisted_image();
  fixture.transaction.start_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL;

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  assert_int_equal(image.id, fixture.image_id);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_string_equal(image.exif_model, "Scratch");
  assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  assert_int_equal(fixture.notification_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
}

static void test_persisted_read_rejects_stale_image_before_transaction()
{
  auto &fixture = test_context();
  dt_image_t image = persisted_image();
  image.id += 1000;
  const dt_image_t original = image;

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  assert_memory_equal(&image, &original, sizeof(image));
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_persisted_read_rejects_outer_transaction()
{
  auto &fixture = test_context();
  for(int invalid_keyword = 0; invalid_keyword < 2; invalid_keyword++)
  {
    std::unique_ptr<Exiv2::Image> source(Exiv2::ImageFactory::open(fixture.path));
    source->readMetadata();
    source->xmpData()["Xmp.dc.subject"] = invalid_keyword ? std::string(1024, 'x') : "contract-keyword";
    source->writeMetadata();
    dt_image_t image = persisted_image();
    const dt_image_t original = image;
    fixture.transaction.start_calls = 0;
    fixture.transaction.release_calls = 0;
    fixture.transaction.rollback_calls = 0;
    fixture.notification_calls = 0;

    assert_true(dt_database_start_transaction_debug());
    assert_true(dt_database_start_transaction_debug());
    assert_true(dt_metadata_set_import(image.id, "Xmp.dc.description", "outer-sentinel"));
    const dt_exif_read_result_t result = dt_test_exif_read_persisted(&image, fixture.path);
    const gboolean owned_after_read = dt_database_transaction_is_owned_by_current_thread();
    gboolean nested_release = FALSE;
    gboolean owned_after_release = FALSE;
    gboolean committed = FALSE;
    if(owned_after_read)
    {
      nested_release = dt_database_release_transaction_debug();
      owned_after_release = dt_database_transaction_is_owned_by_current_thread();
      if(owned_after_release) committed = dt_database_release_transaction_debug();
    }
    if(dt_database_transaction_is_owned_by_current_thread()) dt_database_rollback_transaction();

    GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
    const gboolean sentinel_preserved = !IS_NULL_PTR(description)
                                       && !g_strcmp0((const char *)description->data, "outer-sentinel");
    g_list_free_full(description, dt_free_gpointer);
    assert_int_equal(result, DT_EXIF_READ_PERSIST_ERROR);
    assert_memory_equal(&image, &original, sizeof(image));
    assert_true(owned_after_read);
    assert_true(nested_release);
    assert_true(owned_after_release);
    assert_true(committed);
    assert_true(sentinel_preserved);
    assert_int_equal(fixture.transaction.start_calls, 0);
    assert_int_equal(fixture.transaction.release_calls, 0);
    assert_int_equal(fixture.transaction.rollback_calls, 0);
    assert_int_equal(fixture.notification_calls, 0);
    assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  }
}

static void test_persisted_read_keeps_decoded_camera_fields_after_late_metadata_failure()
{
  auto &fixture = test_context();
  write_persisted_fixture_metadata("contract-keyword");
  dt_image_t image = persisted_image();
  fixture.transaction.release_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL;

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_string_equal(image.exif_model, "Scratch");
  assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  assert_int_equal(fixture.notification_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.transaction.commit_failure_rollback_calls, 1);
  assert_false(dt_database_transaction_is_owned_by_current_thread());
}

static void test_persisted_read_keeps_decoded_camera_fields_after_tag_persistence_failure()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  guint rejected_tag = 0;
  assert_true(dt_tag_new("rejected-tag", &rejected_tag));
  fixture_image->xmpData()["Xmp.dc.subject"] = "rejected-tag";
  fixture_image->writeMetadata();
  char *trigger = g_strdup_printf(
      "CREATE TRIGGER reject_persisted_tag BEFORE INSERT ON tagged_images "
      "WHEN NEW.tagid = %u BEGIN SELECT RAISE(ABORT, 'persisted tag rejected'); END", rejected_tag);
  assert_int_equal(sqlite3_exec(dt_database_get_sqlite3_global(), trigger, nullptr, nullptr, nullptr), SQLITE_OK);

  dt_image_t image = persisted_image();

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_string_equal(image.exif_model, "Scratch");
  assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  assert_false(dt_tag_repository_is_attached(rejected_tag, image.id));
  assert_int_equal(fixture.notification_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 1);
  assert_false(dt_database_transaction_is_owned_by_current_thread());
  assert_int_equal(sqlite3_exec(dt_database_get_sqlite3_global(), "DROP TRIGGER reject_persisted_tag", nullptr, nullptr, nullptr), SQLITE_OK);
  dt_free(trigger);
}

static void test_persisted_read_commits_keyword()
{
  auto &fixture = test_context();
  dt_image_t image = persisted_image();

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);
  const guint tagid = dt_tag_repository_find_by_name("contract-keyword");
  assert_true(tagid > 0);
  assert_true(dt_tag_repository_is_attached(tagid, image.id));
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_persisted_read_keeps_default_usercrop_tag_on_second_read()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->exifData()["Exif.Image.0xc7b5"] = "1/10 1/5 9/10 4/5";
  fixture_image->writeMetadata();
  dt_image_t image = persisted_image();
  Exiv2::Blob blob;
  Exiv2::ExifParser::encode(blob, Exiv2::bigEndian, fixture_image->exifData());

  assert_int_equal(dt_test_exif_read_from_blob(&image, blob.data(), blob.size()), 0);
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);

  const guint tagid = dt_tag_repository_find_by_name("darktable|mode|exif-crop");
  int attachment_count = 0;
  char *sql = g_strdup_printf("SELECT 1 FROM tagged_images WHERE tagid = %u AND imgid = %d", tagid, image.id);
  assert_true(tagid > 0);
  assert_true(dt_tag_repository_is_attached(tagid, image.id));
  assert_int_equal(sqlite3_exec(dt_database_get_sqlite3_global(), sql, count_tag_attachment, &attachment_count,
                               nullptr), SQLITE_OK);
  assert_int_equal(attachment_count, 1);
  assert_true(image.usercrop_status == DT_IMAGE_USERCROP_VALID);
  assert_float_equal(image.usercrop[0], 0.1, 1e-6);
  assert_float_equal(image.usercrop[1], 0.2, 1e-6);
  assert_float_equal(image.usercrop[2], 0.9, 1e-6);
  assert_float_equal(image.usercrop[3], 0.8, 1e-6);
  dt_free(sql);
}

static void test_additional_tags_replaces_owned_gain_maps_on_every_read()
{
  auto &fixture = test_context();
  std::array<uint8_t, 100> opcode_list = {};
  const std::array<uint32_t, 15> values = { GUINT32_TO_BE(1), GUINT32_TO_BE(9), GUINT32_TO_BE(1), GUINT32_TO_BE(0),
                                             GUINT32_TO_BE(80), GUINT32_TO_BE(0), GUINT32_TO_BE(0), GUINT32_TO_BE(1),
                                             GUINT32_TO_BE(1), GUINT32_TO_BE(1), GUINT32_TO_BE(1), GUINT32_TO_BE(1),
                                             GUINT32_TO_BE(1), GUINT32_TO_BE(1), GUINT32_TO_BE(1) };
  for(size_t i = 0; i < values.size(); i++)
    memcpy(opcode_list.data() + 4 * i, &values[i], sizeof(values[i]));
  const uint64_t one_double = GUINT64_TO_BE(UINT64_C(0x3ff0000000000000));
  const auto one = GUINT32_TO_BE(1);
  const auto one_float = GUINT32_TO_BE(0x3f800000);
  memcpy(opcode_list.data() + 60, &one_double, sizeof(one_double));
  memcpy(opcode_list.data() + 68, &one_double, sizeof(one_double));
  memcpy(opcode_list.data() + 76, &one_double, sizeof(one_double));
  memcpy(opcode_list.data() + 84, &one_double, sizeof(one_double));
  memcpy(opcode_list.data() + 92, &one, sizeof(one));
  memcpy(opcode_list.data() + 96, &one_float, sizeof(one_float));
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  Exiv2::DataValue opcode_value(opcode_list.data(), opcode_list.size());
  fixture_image->exifData().add(Exiv2::ExifKey("Exif.Image.OpcodeList2"), &opcode_value);
  fixture_image->writeMetadata();
  dt_image_t image;
  dt_image_init(&image);
  image.dng_gain_maps = g_list_append(nullptr, g_malloc0(sizeof(dt_dng_gain_map_t)));

  dt_test_exif_img_check_additional_tags(&image, fixture.path);
  GList *first = image.dng_gain_maps;
  assert_int_equal(g_list_length(first), 1);
  assert_non_null(first->data);
  assert_int_equal(((dt_dng_gain_map_t *)first->data)->map_gain_count, 1);
  assert_float_equal(((dt_dng_gain_map_t *)first->data)->map_gain[0], 1.0, 1e-6);

  dt_test_exif_img_check_additional_tags(&image, fixture.path);
  assert_int_equal(g_list_length(image.dng_gain_maps), 1);
  assert_non_null(image.dng_gain_maps->data);
  assert_int_equal(((dt_dng_gain_map_t *)image.dng_gain_maps->data)->map_gain_count, 1);
  assert_float_equal(((dt_dng_gain_map_t *)image.dng_gain_maps->data)->map_gain[0], 1.0, 1e-6);

  g_list_free_full(image.dng_gain_maps, dt_free_gpointer);
}

static void test_persisted_read_does_not_store_xmp_fields_after_commit_rollback()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->exifData()["Exif.Photo.ExposureTime"] = Exiv2::URational(1, 125);
  fixture_image->xmpData()["Xmp.xmp.Rating"] = "5";
  fixture_image->xmpData()["Xmp.xmp.Label"] = "Red";
  fixture_image->xmpData()["Xmp.exif.GPSLatitude"] = "45,30.0N";
  fixture_image->xmpData()["Xmp.exif.GPSLongitude"] = "10,0.0E";
  fixture_image->writeMetadata();
  dt_image_t image;
  dt_image_init(&image);
  assert_true(dt_image_repository_load(fixture.image_id, &image));
  dt_image_set_xmp_rating(&image, 1);
  image.color_labels = 1 << DT_COLORLABELS_GREEN;
  image.group_id = image.id;
  image.geoloc.latitude = -1.0;
  image.geoloc.longitude = -2.0;
  dt_image_repository_store(&image);
  dt_image_t baseline;
  dt_image_init(&baseline);
  assert_true(dt_image_repository_load(image.id, &baseline));
  assert_int_equal(dt_image_get_xmp_rating(&baseline), 1);
  assert_int_equal(baseline.color_labels, 1 << DT_COLORLABELS_GREEN);
  assert_float_equal(baseline.geoloc.latitude, -1.0, 1e-6);
  assert_float_equal(baseline.geoloc.longitude, -2.0, 1e-6);
  fixture.transaction.release_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL;

  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_float_equal(image.exif_exposure, 1.0 / 125.0, 1e-6);
  assert_int_equal(dt_image_get_xmp_rating(&image), 1);
  assert_int_equal(image.color_labels, 1 << DT_COLORLABELS_GREEN);
  assert_float_equal(image.geoloc.latitude, -1.0, 1e-6);
  assert_float_equal(image.geoloc.longitude, -2.0, 1e-6);
  dt_image_repository_store(&image);
  dt_image_t reloaded;
  dt_image_init(&reloaded);
  assert_true(dt_image_repository_load(image.id, &reloaded));
  assert_int_equal(dt_image_get_xmp_rating(&reloaded), 1);
  assert_int_equal(reloaded.color_labels, 1 << DT_COLORLABELS_GREEN);
  assert_float_equal(reloaded.geoloc.latitude, -1.0, 1e-6);
  assert_float_equal(reloaded.geoloc.longitude, -2.0, 1e-6);
}

static void test_persisted_read_commits_isolated_mutations()
{
  auto &fixture = test_context();
  write_persisted_fixture_metadata("persisted-keyword");

  fixture.coordinate_transaction = TRUE;
  dt_image_t image = persisted_image();
  GThread *writer = g_thread_new("exif-writer", write_unrelated_image, GINT_TO_POINTER(101));
  GThread *reader = g_thread_new("exif-reader", read_persisted_image, &image);
  g_thread_join(reader);
  g_thread_join(writer);

  GList *creator = dt_metadata_get(image.id, "Xmp.dc.creator", nullptr);
  GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
  GList *rights = dt_metadata_get(image.id, "Xmp.dc.rights", nullptr);
  const guint tagid = dt_tag_repository_find_by_name("persisted-keyword");
  assert_non_null(creator);
  assert_non_null(description);
  assert_non_null(rights);
  assert_string_equal((const char *)creator->data, "Ansel Author");
  assert_string_equal((const char *)description->data, "Ansel Description");
  assert_string_equal((const char *)rights->data, "Ansel Copyright");
  assert_true(tagid > 0);
  assert_true(dt_tag_repository_is_attached(tagid, image.id));
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_string_equal(image.exif_model, "Scratch");
  assert_int_equal(fixture.persisted_read_result, DT_EXIF_READ_OK);
  assert_isolated_transaction_events();
  assert_true(dt_image_repository_find_by_film_and_filename(fixture.film_id, "unrelated-101.jpg")
              > UNKNOWN_IMAGE);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.transaction.commit_failure_rollback_calls, 0);
  g_list_free_full(rights, dt_free_gpointer);
  g_list_free_full(description, dt_free_gpointer);
  g_list_free_full(creator, dt_free_gpointer);
  fixture.coordinate_transaction = FALSE;
}

static void test_persisted_read_rolls_back_isolated_partial_mutations()
{
  auto &fixture = test_context();
  guint rejected_tag = 0;
  assert_true(dt_tag_new("isolated-failure", &rejected_tag));
  write_persisted_fixture_metadata("isolated-failure");
  char *trigger = g_strdup_printf(
      "CREATE TRIGGER reject_isolated_tag BEFORE INSERT ON tagged_images "
      "WHEN NEW.tagid = %u BEGIN SELECT RAISE(ABORT, 'isolated tag rejected'); END", rejected_tag);
  assert_int_equal(sqlite3_exec(dt_database_get_sqlite3_global(), trigger, nullptr, nullptr, nullptr), SQLITE_OK);

  fixture.coordinate_transaction = TRUE;
  dt_image_t image = persisted_image();
  const dt_image_t original = image;
  GThread *writer = g_thread_new("exif-writer", write_unrelated_image, GINT_TO_POINTER(102));
  GThread *reader = g_thread_new("exif-reader", read_persisted_image, &image);
  g_thread_join(reader);
  g_thread_join(writer);

  assert_failed_isolated_read(&image, &original, 102);
  assert_int_equal(fixture.transaction.rollback_calls, 1);
  assert_int_equal(fixture.transaction.commit_failure_rollback_calls, 0);
  assert_false(dt_tag_repository_is_attached(rejected_tag, image.id));
  assert_int_equal(sqlite3_exec(dt_database_get_sqlite3_global(), "DROP TRIGGER reject_isolated_tag", nullptr,
                                nullptr, nullptr), SQLITE_OK);
  dt_free(trigger);
  fixture.coordinate_transaction = FALSE;
}

static void test_persisted_read_rolls_back_isolated_commit_failure()
{
  auto &fixture = test_context();
  write_persisted_fixture_metadata("persisted-keyword");

  fixture.coordinate_transaction = TRUE;
  fixture.transaction.release_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL;
  dt_image_t image = persisted_image();
  const dt_image_t original = image;
  GThread *writer = g_thread_new("exif-writer", write_unrelated_image, GINT_TO_POINTER(103));
  GThread *reader = g_thread_new("exif-reader", read_persisted_image, &image);
  g_thread_join(reader);
  g_thread_join(writer);

  assert_failed_isolated_read(&image, &original, 103);
  assert_int_equal(fixture.transaction.commit_failure_rollback_calls, 1);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_false(dt_database_transaction_is_owned_by_current_thread());
  fixture.coordinate_transaction = FALSE;
}

static void test_persisted_read_imports_exif_only_metadata()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->xmpData().clear();
  fixture_image->exifData()["Exif.Image.Artist"] = "Ansel Author";
  fixture_image->exifData()["Exif.Image.ImageDescription"] = "Ansel Description";
  fixture_image->exifData()["Exif.Image.Copyright"] = "Ansel Copyright";
  fixture_image->writeMetadata();

  dt_image_t image = persisted_image();
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);

  GList *creator = dt_metadata_get(image.id, "Xmp.dc.creator", nullptr);
  GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
  GList *rights = dt_metadata_get(image.id, "Xmp.dc.rights", nullptr);
  assert_non_null(creator);
  assert_non_null(description);
  assert_non_null(rights);
  assert_string_equal((const char *)creator->data, "Ansel Author");
  assert_string_equal((const char *)description->data, "Ansel Description");
  assert_string_equal((const char *)rights->data, "Ansel Copyright");
  g_list_free_full(rights, dt_free_gpointer);
  g_list_free_full(description, dt_free_gpointer);
  g_list_free_full(creator, dt_free_gpointer);
}

static void test_persisted_read_rolls_back_exif_only_metadata()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->xmpData().clear();
  fixture_image->exifData()["Exif.Image.Artist"] = "Ansel Author";
  fixture_image->writeMetadata();

  dt_image_t image = persisted_image();
  fixture.transaction.release_outcome = dt_test_exif_transaction_outcome_t::DT_TEST_EXIF_TRANSACTION_FAIL;
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_PERSIST_ERROR);
  GList *creator = dt_metadata_get(image.id, "Xmp.dc.creator", nullptr);
  assert_null(creator);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.transaction.commit_failure_rollback_calls, 1);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_persisted_read_notifies_for_metadata_only_xmp()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->xmpData().clear();
  fixture_image->xmpData()["Xmp.dc.description"] = "metadata-only";
  fixture_image->writeMetadata();

  dt_image_t image = persisted_image();
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);
  GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
  assert_non_null(description);
  assert_string_equal((const char *)description->data, "metadata-only");
  assert_int_equal(fixture.notification_calls, 0);
  g_list_free_full(description, dt_free_gpointer);
}

static void test_persisted_read_notifies_for_iptc_caption_only()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->xmpData().clear();
  fixture_image->iptcData().clear();
  fixture_image->iptcData()["Iptc.Application2.Caption"] = "iptc-caption-only";
  fixture_image->writeMetadata();

  dt_image_t image = persisted_image();
  assert_int_equal(dt_test_exif_read_persisted(&image, fixture.path), DT_EXIF_READ_OK);
  GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
  assert_non_null(description);
  assert_string_equal((const char *)description->data, "iptc-caption-only");
  assert_int_equal(fixture.notification_calls, 0);
  g_list_free_full(description, dt_free_gpointer);
}

static void test_xmp_persistence_marks_metadata_replacement()
{
  auto &fixture = test_context();
  dt_image_t image = persisted_image();
  assert_true(dt_metadata_set_import(image.id, "Xmp.dc.description", "existing"));
  Exiv2::XmpData xmp_data;
  bool tags_changed = false;
  bool partial = false;

  assert_true(dt_test_exif_start_transaction());
  assert_true(dt_test_exif_apply_xmp_persistence(&image, xmp_data, -1, true, &tags_changed, &partial));
  assert_false(tags_changed);
  assert_false(partial);
  assert_true(dt_test_exif_release_transaction());
  GList *description = dt_metadata_get(image.id, "Xmp.dc.description", nullptr);
  assert_null(description);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_generic_read_keeps_scratch_fields_without_persistence()
{
  auto &fixture = test_context();
  dt_image_t image;
  dt_image_init(&image);

  assert_int_equal(dt_test_exif_read(&image, fixture.path), DT_EXIF_READ_OK);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_string_equal(image.exif_model, "Scratch");
  std::array<char, DT_DATETIME_EXIF_LENGTH> datetime = {};
  assert_true(dt_datetime_img_to_exif(datetime.data(), datetime.size(), &image));
  assert_memory_equal(datetime.data(), "2012", 4);
  dt_variables_params_t *params = nullptr;
  dt_variables_params_init(&params);
  params->img = &image;
  std::string pattern = "$(EXIF.YEAR)";
  char *year = dt_variables_expand(params, pattern.data(), FALSE);
  assert_string_equal(year, "2012");
  dt_free(year);
  dt_variables_params_destroy(params);
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_generic_read_keeps_persisted_image_database_free()
{
  auto &fixture = test_context();
  dt_image_t image = persisted_image();

  assert_int_equal(dt_test_exif_read(&image, fixture.path), DT_EXIF_READ_OK);
  assert_string_equal(image.exif_maker, "AnselFixture");
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(dt_tag_repository_find_by_name("contract-keyword"), 0);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_generic_read_keeps_iptc_and_xmp_image_fields()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->iptcData()["Iptc.Application2.DateCreated"] = "2011-02-03";
  fixture_image->iptcData()["Iptc.Application2.TimeCreated"] = "04:05:06";
  fixture_image->xmpData()["Xmp.exif.GPSAltitude"] = "123/1";
  fixture_image->xmpData()["Xmp.exif.GPSAltitudeRef"] = "0";
  fixture_image->xmpData()["Xmp.exifEX.LensModel"] = "lang=x-default Lens Fixture";
  fixture_image->writeMetadata();

  dt_image_t image;
  dt_image_init(&image);
  assert_int_equal(dt_test_exif_read(&image, fixture.path), DT_EXIF_READ_OK);
  std::array<char, DT_DATETIME_EXIF_LENGTH> datetime = {};
  assert_true(dt_datetime_img_to_exif(datetime.data(), datetime.size(), &image));
  assert_memory_equal(datetime.data(), "2011", 4);
  assert_float_equal(image.geoloc.elevation, 123.0, 1e-6);
  assert_string_equal(image.exif_lens, "Lens Fixture");
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.notification_calls, 0);
}

static void test_generic_read_does_not_rollback_unrelated_write()
{
  auto &fixture = test_context();
  fixture.coordinate_transaction = TRUE;
  for(int iteration = 0; iteration < 100; iteration++)
  {
    fixture.reader_reached_datetime = FALSE;
    fixture.writer_may_write = FALSE;
    fixture.writer_finished = FALSE;
    // the writer records two events per iteration, and the log holds four
    fixture.transaction_event_count = 0;
    dt_image_t image;
    dt_image_init(&image);
    GThread *writer = g_thread_new("exif-writer", write_unrelated_image, GINT_TO_POINTER(iteration));
    GThread *reader = g_thread_new("exif-reader", read_scratch_image, &image);

    g_mutex_lock(&fixture.coordination_mutex);
    while(!fixture.reader_reached_datetime) g_cond_wait(&fixture.coordination_condition, &fixture.coordination_mutex);
    g_mutex_unlock(&fixture.coordination_mutex);
    g_thread_join(reader);

    g_mutex_lock(&fixture.coordination_mutex);
    fixture.writer_may_write = TRUE;
    g_cond_broadcast(&fixture.coordination_condition);
    while(!fixture.writer_finished) g_cond_wait(&fixture.coordination_condition, &fixture.coordination_mutex);
    g_mutex_unlock(&fixture.coordination_mutex);
    g_thread_join(writer);

    char *filename = g_strdup_printf("unrelated-%d.jpg", iteration);
    assert_true(dt_image_repository_find_by_film_and_filename(fixture.film_id, filename) > UNKNOWN_IMAGE);
    dt_free(filename);
  }
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  assert_int_equal(fixture.notification_calls, 0);
  fixture.coordinate_transaction = FALSE;
}

enum class dt_test_exif_file_lifetime_t
{
  RETAIN,
  REMOVE_AFTER_STAT
};

static void assert_pfm_fallbacks_survive_failed_read(const char *path_template,
                                                     const dt_test_exif_file_lifetime_t file_lifetime)
{
  const bool remove_after_stat = file_lifetime == dt_test_exif_file_lifetime_t::REMOVE_AFTER_STAT;
  auto &fixture = test_context();
  g_autofree char *path = nullptr;
  const int fd = g_file_open_tmp(path_template, &path, nullptr);
  assert_true(fd >= 0);
  g_close(fd, nullptr);
  assert_true(g_file_set_contents(path, "PF\n1 1\n-1.0\n\0\0\0\0", 16, nullptr));
  const time_t timestamp = 981173106;
  struct utimbuf times = { .actime = timestamp, .modtime = timestamp };
  assert_int_equal(g_utime(path, &times), 0);

  dt_image_t image;
  dt_image_t expected;
  dt_image_init(&image);
  dt_image_init(&expected);
  dt_datetime_unix_to_img(&expected, &timestamp);
  fixture.unlink_after_datetime_path = remove_after_stat ? path : nullptr;
  assert_int_equal(dt_test_exif_read(&image, path), DT_EXIF_READ_PARTIAL);
  assert_null(fixture.unlink_after_datetime_path);
  assert_int_equal(g_file_test(path, G_FILE_TEST_EXISTS), !remove_after_stat);
  assert_true(image.flags & DT_IMAGE_HDR);
  assert_int_equal(image.exif_datetime_taken, expected.exif_datetime_taken);
  assert_int_equal(fixture.transaction.start_calls, 0);
  assert_int_equal(fixture.transaction.release_calls, 0);
  assert_int_equal(fixture.transaction.rollback_calls, 0);
  g_remove(path);
}

static void test_generic_read_retains_pfm_fallbacks()
{
  assert_pfm_fallbacks_survive_failed_read("ansel-test-exif-fallback-XXXXXX.pfm",
                                           dt_test_exif_file_lifetime_t::RETAIN);
}

static void test_generic_read_retains_fallbacks_when_file_disappears_after_stat()
{
  assert_pfm_fallbacks_survive_failed_read("ansel-test-exif-unlink-XXXXXX.pfm",
                                           dt_test_exif_file_lifetime_t::REMOVE_AFTER_STAT);
}

static void test_generic_read_keeps_exif_rating_when_xmp_rating_is_malformed()
{
  auto &fixture = test_context();
  std::unique_ptr<Exiv2::Image> fixture_image(Exiv2::ImageFactory::open(fixture.path));
  assert_non_null(fixture_image.get());
  fixture_image->readMetadata();
  fixture_image->exifData()["Exif.Image.Rating"] = uint16_t(4);
  fixture_image->xmpData()["Xmp.xmp.Rating"] = "not-a-number";
  fixture_image->writeMetadata();

  dt_image_t image;
  dt_image_init(&image);

  assert_int_equal(dt_test_exif_read(&image, fixture.path), DT_EXIF_READ_PARTIAL);
  assert_int_equal(dt_image_get_xmp_rating(&image), 4);
}

static void test_color_calibration_requires_complete_matrix()
{
#if EXIV2_TEST_VERSION(0, 27, 4)
  const int calibration_count = 3;
#else
  const int calibration_count = 2;
#endif
  // Exercise each numbered pair, including a present illuminant with no usable matrix.
  for(int number = 1; number <= calibration_count; ++number)
  {
    Exiv2::ExifData data;
    std::array<float, 9> matrix = { NAN };
    const std::string suffix = std::to_string(number);
    const std::string matrix_key = "Exif.Image.ColorMatrix" + suffix;
    const std::string illuminant_key = "Exif.Image.CalibrationIlluminant" + suffix;
    data[illuminant_key] = uint16_t(DT_LS_D65);
    assert_int_equal(_exif_read_color_calibration(data, number, matrix.data()), DT_LS_Unknown);
    assert_true(isnan(matrix[0]));

    data[matrix_key] = "1/1 0/1";
    assert_int_equal(_exif_read_color_calibration(data, number, matrix.data()), DT_LS_Unknown);
    assert_true(isnan(matrix[0]));

    data[matrix_key] = "2/1 0/1 0/1 0/1 2/1 0/1 0/1 0/1 2/1";
    assert_int_equal(_exif_read_color_calibration(data, number, matrix.data()), DT_LS_D65);
    assert_float_equal(matrix[0], 2.0f, 1e-6);
    assert_float_equal(matrix[8], 2.0f, 1e-6);

    data.erase(data.findKey(Exiv2::ExifKey(illuminant_key)));
    assert_int_equal(_exif_read_color_calibration(data, number, matrix.data()), DT_LS_Unknown);
    assert_float_equal(matrix[0], 2.0f, 1e-6);
  }
}

static void test_color_matrix_preserves_selection_and_unknown_fallback()
{
  const float below_weight = (1.0f / 6500 - 1.0f / 7500) / (1.0f / 5000 - 1.0f / 7500);
  struct calibration_case_t
  {
    dt_dng_illuminant_t first;
    dt_dng_illuminant_t second;
    float expected;
  };
  const std::array<calibration_case_t, 7> cases = {{
    { DT_LS_Unknown, DT_LS_Unknown, 2.0f },
    { DT_LS_Other, DT_LS_Unknown, 4.0f },
    { DT_LS_Other, DT_LS_Other, NAN },
    { DT_LS_D50, DT_LS_Unknown, 2.0f },
    { DT_LS_Unknown, DT_LS_D75, 4.0f },
    { DT_LS_D65, DT_LS_D75, 2.0f },
    { DT_LS_D50, DT_LS_D75, below_weight * 2.0f + (1.0f - below_weight) * 4.0f },
  }};
  // Check known-temperature selection separately from the legacy unknown-illuminant fallback.
  for(const auto &sample : cases)
  {
    dt_image_t image;
    dt_image_init(&image);
    Exiv2::ExifData data;
    data["Exif.Image.ColorMatrix1"] = "2/1 0/1 0/1 0/1 2/1 0/1 0/1 0/1 2/1";
    data["Exif.Image.ColorMatrix2"] = "4/1 0/1 0/1 0/1 4/1 0/1 0/1 0/1 4/1";
    data["Exif.Image.CalibrationIlluminant1"] = uint16_t(sample.first);
    data["Exif.Image.CalibrationIlluminant2"] = uint16_t(sample.second);
    _exif_decode_color_matrix(&image, data);
    if(isnan(sample.expected))
    {
      assert_true(isnan(image.d65_color_matrix[0]));
      continue;
    }
    for(int i = 0; i < 9; ++i)
    {
      const float expected = i % 4 == 0 ? sample.expected : 0.0f;
      assert_float_equal(image.d65_color_matrix[i], expected, 1e-6);
    }
  }
}

static void test_scratch_exif_preserves_camera_fields()
{
  dt_image_t image;
  dt_image_init(&image);
  Exiv2::ExifData data;
  data["Exif.Image.Make"] = "Canon";
  data["Exif.Image.Model"] = "Fixture";
  data["Exif.Photo.ExposureTime"] = Exiv2::URational(1, 125);
  data["Exif.Photo.FNumber"] = Exiv2::URational(4, 1);
  data["Exif.Photo.ISOSpeedRatings"] = uint16_t(200);
  data["Exif.Photo.FocalLength"] = Exiv2::URational(50, 1);
  data["Exif.Photo.FocalLengthIn35mmFilm"] = uint16_t(75);
  data["Exif.CanonFi.FocusDistanceUpper"] = uint16_t(200);
  data["Exif.CanonFi.FocusDistanceLower"] = uint16_t(100);
  data["Exif.Image.Orientation"] = uint16_t(6);
  data["Exif.GPSInfo.GPSLatitude"] = "45/1 30/1 0/1";
  data["Exif.GPSInfo.GPSLatitudeRef"] = "N";
  data["Exif.GPSInfo.GPSLongitude"] = "10/1 0/1 0/1";
  data["Exif.GPSInfo.GPSLongitudeRef"] = "E";
  data["Exif.GPSInfo.GPSAltitude"] = Exiv2::URational(12, 1);
  data["Exif.GPSInfo.GPSAltitudeRef"] = uint8_t(0);
  data["Exif.Photo.LensModel"] = "Fixture lens";
  data["Exif.Image.ColorMatrix1"] = "1/1 0/1 0/1 0/1 1/1 0/1 0/1 0/1 1/1";
  data["Exif.Image.CalibrationIlluminant1"] = uint16_t(DT_LS_D65);

  bool partial = false;
  assert_true(_exif_decode_exif_data(&image, data, false, &partial));
  assert_float_equal(image.exif_exposure, 1.0 / 125.0, 1e-6);
  assert_float_equal(image.exif_aperture, 4.0, 1e-6);
  assert_float_equal(image.exif_iso, 200.0, 1e-6);
  assert_float_equal(image.exif_focal_length, 50.0, 1e-6);
  assert_float_equal(image.exif_crop, 1.5, 1e-6);
  assert_float_equal(image.exif_focus_distance, 1.5, 1e-6);
  assert_int_equal(image.orientation, dt_image_orientation_to_flip_bits(6));
  assert_float_equal(image.geoloc.latitude, 45.5, 1e-6);
  assert_float_equal(image.geoloc.longitude, 10.0, 1e-6);
  assert_float_equal(image.geoloc.elevation, 12.0, 1e-6);
  assert_string_equal(image.exif_lens, "Fixture lens");
  for(int i = 0; i < 9; i++)
  {
    const float expected = i % 4 == 0 ? 1.0f : 0.0f;
    assert_float_equal(image.d65_color_matrix[i], expected, 1e-6);
  }
  assert_int_equal(test_context().transaction.start_calls, 0);
}

int main(int argc, char *argv[])
{
  auto &fixture = test_context();
  fixture.rawspeed_datadir = g_dir_make_tmp("ansel-test-exif-data-XXXXXX", nullptr);
  if(IS_NULL_PTR(fixture.rawspeed_datadir)) return 1;
  char *rawspeed_dir = g_build_filename(fixture.rawspeed_datadir, "rawspeed", nullptr);
  char *cameras
      = g_build_filename(ANSEL_TEST_SOURCE_DIR, "src", "external", "rawspeed", "data", "cameras.xml", nullptr);
  const gboolean prepared = g_mkdir(rawspeed_dir, 0700) == 0 && g_file_test(cameras, G_FILE_TEST_IS_REGULAR);
  GFile *source = prepared ? g_file_new_for_path(cameras) : nullptr;
  char *destination_path = g_build_filename(rawspeed_dir, "cameras.xml", nullptr);
  GFile *destination = prepared ? g_file_new_for_path(destination_path) : nullptr;
  const gboolean copied
      = prepared && g_file_copy(source, destination, G_FILE_COPY_OVERWRITE, nullptr, nullptr, nullptr, nullptr);
  if(!IS_NULL_PTR(destination)) g_object_unref(destination);
  if(!IS_NULL_PTR(source)) g_object_unref(source);
  dt_free(cameras);
  if(copied) dt_loc_init_datadir(nullptr, fixture.rawspeed_datadir);
  const std::array<CMUnitTest, 28> tests = { {
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_color_calibration_requires_complete_matrix>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_color_matrix_preserves_selection_and_unknown_fallback>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_no_argument_integer_result_is_logged_then_called_once>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_scratch_exif_preserves_camera_fields>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_rolls_back_begin_failure>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_rejects_stale_image_before_transaction>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_rejects_outer_transaction>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_keeps_decoded_camera_fields_after_late_metadata_failure>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_keeps_decoded_camera_fields_after_tag_persistence_failure>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_commits_keyword>,
                                       run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(
           run_cmocka_test<test_persisted_read_keeps_default_usercrop_tag_on_second_read>,
           run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(
           run_cmocka_test<test_additional_tags_replaces_owned_gain_maps_on_every_read>,
           run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(
           run_cmocka_test<test_persisted_read_does_not_store_xmp_fields_after_commit_rollback>,
           run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_commits_isolated_mutations>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(
          run_cmocka_test<test_persisted_read_rolls_back_isolated_partial_mutations>,
          run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(
          run_cmocka_test<test_persisted_read_rolls_back_isolated_commit_failure>,
          run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_imports_exif_only_metadata>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_rolls_back_exif_only_metadata>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_notifies_for_metadata_only_xmp>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_persisted_read_notifies_for_iptc_caption_only>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_xmp_persistence_marks_metadata_replacement>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_generic_read_keeps_scratch_fields_without_persistence>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_generic_read_keeps_persisted_image_database_free>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_generic_read_keeps_iptc_and_xmp_image_fields>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_generic_read_does_not_rollback_unrelated_write>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
      cmocka_unit_test_setup_teardown(run_cmocka_test<test_generic_read_retains_pfm_fallbacks>,
                                      run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(
           run_cmocka_test<test_generic_read_retains_fallbacks_when_file_disappears_after_stat>,
           run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
       cmocka_unit_test_setup_teardown(
           run_cmocka_test<test_generic_read_keeps_exif_rating_when_xmp_rating_is_malformed>,
           run_cmocka_fixture<setup_fixture>, run_cmocka_fixture<teardown_fixture>),
   } };

  const int result
      = copied ? _cmocka_run_group_tests("exif_read_contract", tests.data(), tests.size(), nullptr, nullptr) : 1;
  g_remove(destination_path);
  g_rmdir(rawspeed_dir);
  g_rmdir(fixture.rawspeed_datadir);
  dt_free(destination_path);
  dt_free(rawspeed_dir);
  dt_free(fixture.rawspeed_datadir);
  fixture.rawspeed_datadir = nullptr;
  return result;
}
