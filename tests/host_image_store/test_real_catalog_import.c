#define _POSIX_C_SOURCE 200809L
#include "katmed_image_store.h"
#include "katmed_images_internal.h"
#include "esp_err.h"
#include "esp_littlefs.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const KatmedGeneratedCatalog katmed_generated_catalog = {.profile_count=1};
static unsigned char *jpeg[2];
static KatmedStorage captured_storage;
static unsigned asset_changes;
static unsigned directory_reads;
static bool fail_directory_read_after_entry, fail_directory_read_next, fail_directory_close;
static bool fail_render_cache_unlink;
static bool fail_image_metadata_close, fail_image_metadata_rewind;
static bool fail_image_seek;
int __real_fclose(FILE *stream);
int __wrap_fclose(FILE *stream)
{
    int result=__real_fclose(stream);
    if (fail_image_metadata_close) {
        fail_image_metadata_close=false;
        errno=EIO;
        return EOF;
    }
    return result;
}
int __real_fseek(FILE *stream, long offset, int whence);
int __wrap_fseek(FILE *stream, long offset, int whence)
{
    if (fail_image_seek && offset==17 && whence==SEEK_SET) {
        fail_image_seek=false;
        errno=EIO;
        return -1;
    }
    if (fail_image_metadata_rewind && offset==0 && whence==SEEK_SET) {
        fail_image_metadata_rewind=false;
        errno=EIO;
        return -1;
    }
    return __real_fseek(stream,offset,whence);
}

DIR *__real_opendir(const char *name);
DIR *__wrap_opendir(const char *name)
{
    if (!strcmp(name, "ke/user-images")) ++directory_reads;
    return __real_opendir(name);
}
struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir)
{
    if (fail_directory_read_next) {
        fail_directory_read_next=false;
        errno=EIO;
        return NULL;
    }
    struct dirent *entry=__real_readdir(dir);
    if (fail_directory_read_after_entry && entry && entry->d_name[0]!='.') {
        fail_directory_read_after_entry=false;
        fail_directory_read_next=true;
    }
    return entry;
}
int __real_closedir(DIR *dir);
int __wrap_closedir(DIR *dir)
{
    int result=__real_closedir(dir);
    if (fail_directory_close) {
        fail_directory_close=false;
        errno=EIO;
        return -1;
    }
    return result;
}
int __real_unlink(const char *path);
int __wrap_unlink(const char *path)
{
    if (fail_render_cache_unlink && !strcmp(path, "ke/.render-cache.bin")) {
        errno=EIO;
        return -1;
    }
    return __real_unlink(path);
}
static unsigned store_wait_begin, store_wait_end, validation_wait_begin,
                validation_wait_end;
static uint8_t last_validation_acquired;
void katmed_images_render_trace(KatmedRenderInnerPhase phase, bool begin,
                                uint8_t outcome)
{
    if (phase==KATMED_RENDER_INNER_STORE_WAIT) {
        if (begin) ++store_wait_begin; else ++store_wait_end;
    } else if (phase==KATMED_RENDER_INNER_VALIDATION_WAIT) {
        if (begin) ++validation_wait_begin;
        else { ++validation_wait_end; last_validation_acquired=outcome; }
    }
}
void katmed_images_assets_changed(void) { ++asset_changes; }
KatmedImageStatus katmed_images_mount_storage(KatmedStorage storage)
{ captured_storage=storage; return KATMED_IMAGE_OK; }
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *label)
{
    static const esp_partition_t p={.size=0x1ca000};
    assert(type==1 && subtype==0x83 && !strcmp(label,"user_images"));return &p;
}
static size_t jpeg_size[2];
static size_t total_bytes = 1024u * 1024u;
static size_t used_bytes;
static int fail_validation;
static bool fail_mutex;
static int mutex_wait_ticks;
static unsigned source_leases;
static size_t fail_read_after = (size_t)-1;
static size_t bytes_read;
static unsigned random_id = 0x12345678u;
static uint32_t slideshow_rng_state;

void test_set_space(size_t total, size_t used) { total_bytes = total; used_bytes = used; }

const KatmedImageVariant *katmed_images_variant(uint32_t index, uint32_t profile)
{
    static KatmedImageVariant variants[2];
    if (index >= 2u || profile != 0u) return NULL;
    variants[index] = (KatmedImageVariant){.offset=index==0?0u:((uint32_t)jpeg_size[0]+3u)&~3u,
        .length=(uint32_t)jpeg_size[index], .width=240u, .height=240u};
    return &variants[index];
}

KatmedImageStatus katmed_images_validate_variant(uint32_t index, uint32_t profile)
{
    return index < 2u && profile == 0u && !fail_validation
        ? KATMED_IMAGE_OK : KATMED_IMAGE_BAD_CATALOG;
}

KatmedImageStatus katmed_images_read_variant(uint32_t index, uint32_t profile,
                                              uint32_t position, uint8_t *dst,
                                              size_t wanted, size_t *actual)
{
    if (index >= 2u || profile != 0u || actual == NULL || position > jpeg_size[index])
        return KATMED_IMAGE_BAD_RANGE;
    if (bytes_read >= fail_read_after) return KATMED_IMAGE_IO_ERROR;
    size_t available = jpeg_size[index] - position;
    if (wanted > available) wanted = available;
    if (fail_read_after != (size_t)-1 && wanted > fail_read_after - bytes_read)
        wanted = fail_read_after - bytes_read;
    memcpy(dst, jpeg[index] + position, wanted);
    *actual = wanted;
    bytes_read += wanted;
    return KATMED_IMAGE_OK;
}

esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *config)
{
    assert(!config->format_if_mount_failed);
    return ESP_OK;
}
esp_err_t esp_vfs_littlefs_unregister(const char *label) { (void)label; return ESP_OK; }
esp_err_t esp_littlefs_info(const char *label, size_t *total, size_t *used)
{
    (void)label; *total = total_bytes; *used = used_bytes; return ESP_OK;
}
uint32_t esp_random(void)
{
    if (!slideshow_rng_state) return ++random_id;
    uint32_t word = slideshow_rng_state;
    word ^= word << 13;
    word ^= word >> 17;
    word ^= word << 5;
    slideshow_rng_state = word;
    return word;
}
const char *esp_err_to_name(esp_err_t error) { (void)error; return "test"; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (void *)1; }
int xSemaphoreTake(SemaphoreHandle_t mutex, int ticks)
{
    (void)mutex;
    mutex_wait_ticks = ticks;
    return fail_mutex ? 0 : pdTRUE;
}
int xSemaphoreGive(SemaphoreHandle_t mutex) { (void)mutex; return pdTRUE; }

static void load_jpeg(const char *path, unsigned slot)
{
    FILE *stream = fopen(path, "rb"); assert(stream);
    assert(fseek(stream, 0, SEEK_END) == 0);
    long length = ftell(stream); assert(length > 0);
    assert(fseek(stream, 0, SEEK_SET) == 0);
    jpeg_size[slot] = (size_t)length;
    jpeg[slot] = malloc(jpeg_size[slot]); assert(jpeg[slot]);
    assert(fread(jpeg[slot], 1u, jpeg_size[slot], stream) == jpeg_size[slot]);
    assert(fclose(stream) == 0);
}

static bool exists(const char *path)
{
    struct stat info;
    return lstat(path, &info) == 0;
}

static void assert_same_file(const char *path, const unsigned char *expected, size_t size)
{
    unsigned char *actual = malloc(size); assert(actual);
    FILE *stream = fopen(path, "rb"); assert(stream);
    assert(fread(actual, 1u, size, stream) == size);
    assert(fgetc(stream) == EOF);
    assert(fclose(stream) == 0);
    assert(memcmp(actual, expected, size) == 0);
    free(actual);
}

static unsigned count_managed(void)
{
    DIR *dir = opendir("ke/user-images"); assert(dir);
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL)
        if (strncmp(entry->d_name, "cat-", 4u) == 0 ||
            strncmp(entry->d_name, "img-", 4u) == 0) ++count;
    closedir(dir);
    return count;
}

bool katmed_source_writer_enter(void) { ++source_leases; return true; }
void katmed_source_writer_leave(void)
{
    assert(source_leases > 0);
    --source_leases;
}

static void seed_file(const char *path, unsigned slot)
{
    FILE *f=fopen(path,"wb"); assert(f);
    assert(fwrite(jpeg[slot],1,jpeg_size[slot],f)==jpeg_size[slot]);
    assert(fclose(f)==0);
}

static void check_paged_inventory(void)
{
    for (unsigned id = 34; id > 0; --id) {
        char path[48];
        (void)snprintf(path, sizeof(path), "ke/user-images/img-%08x.jpg", id);
        seed_file(path, 0);
    }
    KatmedUserImageInfo items[KATMED_IMAGE_STORE_PAGE_MAX];
    KatmedImageStoreStats stats;
    size_t count = 1;
    directory_reads = 0;
    fail_directory_close = true;
    assert(katmed_image_store_free_bytes()==total_bytes-used_bytes);
    assert(directory_reads==0);
    assert(fail_directory_close);
    puts("Render-cache space check opens no directory with 34 uploaded images");
    assert(katmed_image_store_page(0, items, KATMED_IMAGE_STORE_PAGE_MAX,
                                   &count, &stats)==KATMED_IMAGE_IO_ERROR);
    assert(!fail_directory_close && count==0);
    KatmedLocalImageInventory inventory = {.selected=99};
    const uint32_t generation = katmed_image_store_local_generation();
    const unsigned reads_before_contention = directory_reads;
    fail_mutex = true;
    assert(katmed_image_store_local_pick(1, false, &inventory)==KATMED_IMAGE_UNAVAILABLE);
    assert(mutex_wait_ticks == 0);
    assert(directory_reads == reads_before_contention && inventory.selected == 99);
    assert(source_leases == 0 && katmed_image_store_local_generation() == generation);
    fail_mutex = false;

    fail_directory_close = true;
    assert(katmed_image_store_local_pick(1, false, &inventory)==KATMED_IMAGE_IO_ERROR);
    assert(!fail_directory_close && inventory.selected==99);
    assert(katmed_image_store_local_pick(1, false, &inventory)==KATMED_IMAGE_OK);
    assert(inventory.contains_current && inventory.count==34 && inventory.selected==2);
    puts("Slideshow selection skips a held store lock and recovers on the next call");
    puts("A failed directory close invalidates the image page and slideshow selection");
    unsigned selected[35] = {0};
    const unsigned reads_before_random = directory_reads;
    slideshow_rng_state = UINT32_C(0xcc9e2d51);
    for (unsigned trial = 0; trial < 4096; ++trial) {
        assert(katmed_image_store_local_pick(1, true, &inventory)==KATMED_IMAGE_OK);
        assert(inventory.contains_current && inventory.count==34);
        assert(inventory.selected >= 2 && inventory.selected <= 34);
        ++selected[inventory.selected];
    }
    slideshow_rng_state = 0;
    /* The mean is about 124. Leave ample room for the deterministic sample
     * while rejecting the strong positional bias of the old selector. */
    unsigned smallest = 4096, largest = 0;
    for (unsigned id = 2; id <= 34; ++id) {
        if (selected[id] < smallest) smallest = selected[id];
        if (selected[id] > largest) largest = selected[id];
    }
    printf("Random local slideshow: %u–%u picks per eligible image in 4096 selections\n", smallest, largest);
    assert(smallest >= 72 && largest <= 180);
    assert(directory_reads == reads_before_random + 4096);

    const struct { uint32_t offset; size_t length; unsigned scans; } pages[] = {
        {0, 16, 1}, {16, 16, 3}, {17, 16, 4}, {32, 2, 4}, {UINT32_MAX, 0, 1},
    };
    for (size_t i = 0; i < sizeof(pages)/sizeof(pages[0]); ++i) {
        size_t count = 0;
        directory_reads = 0;
        assert(katmed_image_store_page(pages[i].offset, items, KATMED_IMAGE_STORE_PAGE_MAX,
                                       &count, &stats)==KATMED_IMAGE_OK);
        printf("Image page offset %u: directory opens %u, rows %zu\n",
               pages[i].offset, directory_reads, count);
        assert(directory_reads<=pages[i].scans && count==pages[i].length && stats.image_count==34);
        for (size_t j = 0; j < count; ++j) assert(items[j].id==pages[i].offset+j+1);
    }
    for (uint32_t id = 1; id <= 34; ++id)
        assert(katmed_image_store_remove(id)==KATMED_IMAGE_OK);
    puts("Ordered image pages, partial final page and out-of-range offset PASS");
}

int main(int argc, char **argv)
{
    assert(argc==3); load_jpeg(argv[1],0); load_jpeg(argv[2],1);
    assert(mkdir("ke",0700)==0);
    assert(mkdir("ke/factory-images",0700)==0);
    seed_file("ke/factory-images/cat-00-0.jpg",0);
    seed_file("ke/factory-images/cat-01-0.jpg",1);
    assert(mkdir("ke/user-images",0700)==0);
    seed_file("ke/user-images/.upload-00000001.tmp",0);
    fail_directory_close=true;
    assert(katmed_image_store_mount()==KATMED_IMAGE_IO_ERROR);
    assert(!fail_directory_close && !exists("ke/user-images/.upload-00000001.tmp"));
    assert(katmed_image_store_mount()==KATMED_IMAGE_OK);
    assert(katmed_images_mount_partition()==KATMED_IMAGE_OK);
    unsigned char crossing[16];size_t actual=0;
    const uint32_t padded=((uint32_t)jpeg_size[0]+3u)&~3u;
    const uint32_t start=(uint32_t)jpeg_size[0]-4u;
    assert(captured_storage.read(NULL,start,crossing,sizeof(crossing),&actual));
    assert(actual==sizeof(crossing));
    assert(store_wait_begin && store_wait_begin==store_wait_end &&
           validation_wait_begin && validation_wait_begin==validation_wait_end &&
           last_validation_acquired==1u);
    for (size_t n=0;n<sizeof(crossing);++n) {
        uint32_t position=start+(uint32_t)n;
        unsigned char expected=position<jpeg_size[0]?jpeg[0][position]:position<padded?0xff:jpeg[1][position-padded];
        assert(crossing[n]==expected);
    }
    assert(captured_storage.read(NULL,17u,crossing,sizeof(crossing),&actual));
    assert(!memcmp(crossing,jpeg[0]+17,sizeof(crossing)));
    assert(captured_storage.read_detailed!=NULL);
    KatmedImageIoFailure detail={0};fail_mutex=true;
    assert(!captured_storage.read_detailed(NULL,0,crossing,sizeof(crossing),&actual,&detail));
    assert(actual==0 && detail.stage==KATMED_IMAGE_IO_VALIDATION_LOCK && detail.status==KATMED_IMAGE_UNAVAILABLE);
    assert(validation_wait_begin==validation_wait_end && last_validation_acquired==0u);
    fail_mutex=false;
    /* Close the cached first file, then inject a missing standard file in this test-only mount. */
    assert(captured_storage.read(NULL,padded,crossing,sizeof(crossing),&actual));
    assert(rename("ke/factory-images/cat-00-0.jpg","ke/factory-images/held.jpg")==0);
    assert(!captured_storage.read_detailed(NULL,0,crossing,sizeof(crossing),&actual,&detail));
    assert(detail.stage==KATMED_IMAGE_IO_FILE_OPEN && detail.status==KATMED_IMAGE_NOT_FOUND);
    assert(rename("ke/factory-images/held.jpg","ke/factory-images/cat-00-0.jpg")==0);
    assert(captured_storage.read_detailed(NULL,0,crossing,sizeof(crossing),&actual,&detail));
    assert(actual==sizeof(crossing) && detail.stage==KATMED_IMAGE_IO_NONE && detail.status==KATMED_IMAGE_OK);
    fail_image_seek=true;
    assert(!captured_storage.read_detailed(NULL,17u,crossing,sizeof(crossing),&actual,&detail));
    assert(!fail_image_seek && actual==0 && detail.stage==KATMED_IMAGE_IO_FILE_SEEK && detail.status==KATMED_IMAGE_IO_ERROR);
    assert(captured_storage.read_detailed(NULL,17u,crossing,sizeof(crossing),&actual,&detail));
    assert(actual==sizeof(crossing) && !memcmp(crossing,jpeg[0]+17,sizeof(crossing)));

    KatmedUserImageInfo standard={0}, again={0}, uploaded={0};
    assert(katmed_image_store_import_catalog(0,0,&standard)==KATMED_IMAGE_OK);
    assert(standard.id==UINT32_C(0x80000000));
    assert(katmed_image_store_import_catalog(0,0,&again)==KATMED_IMAGE_OK);
    assert(again.id==standard.id && again.bytes==jpeg_size[0] && count_managed()==0);
    assert(katmed_image_store_import_catalog(0,1,&again)==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_remove(standard.id)==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_remove(UINT32_C(0xffffffff))==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_get(UINT32_C(0x800000ff),&again)==KATMED_IMAGE_BAD_ID);
    KatmedImageReader reader={0};
    assert(katmed_image_store_open_read(standard.id,&reader,&again)==KATMED_IMAGE_OK);
    unsigned char bytes[32]; size_t got=0;
    assert(katmed_image_store_read(reader,bytes,sizeof(bytes),&got)==KATMED_IMAGE_OK);
    assert(got==sizeof(bytes) && !memcmp(bytes,jpeg[0],sizeof(bytes)));
    assert(katmed_image_store_close_read(reader)==KATMED_IMAGE_OK);
    test_set_space(total_bytes,total_bytes);
    /* Referring to a standard file consumes no extra filesystem space. */
    assert(katmed_image_store_import_catalog(1,0,&again)==KATMED_IMAGE_OK);
    KatmedImageUpload upload={0};
    assert(katmed_image_store_upload_begin(jpeg_size[1],&upload)==KATMED_IMAGE_NO_SPACE);
    test_set_space(2u*1024u*1024u,0);
    assert(jpeg_size[1] > 2u);
    assert(jpeg[1][jpeg_size[1]-2u]==0xff && jpeg[1][jpeg_size[1]-1u]==0xd9);
    size_t truncated = jpeg_size[1]-2u;
    assert(katmed_image_store_upload_begin(truncated,&upload)==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_write(upload,jpeg[1],truncated)==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_commit(upload,&uploaded)==KATMED_IMAGE_BAD_CATALOG);
    assert(katmed_image_store_list(0,&again)==KATMED_IMAGE_NOT_FOUND);
    static const unsigned char trailing[] = {0, 0, 0};
    assert(katmed_image_store_upload_begin(jpeg_size[1]+sizeof(trailing),&upload)==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_write(upload,jpeg[1],jpeg_size[1])==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_write(upload,trailing,sizeof(trailing))==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_commit(upload,&uploaded)==KATMED_IMAGE_OK);
    assert(uploaded.bytes==jpeg_size[1]+sizeof(trailing));
    assert(!(uploaded.id&UINT32_C(0x80000000)) && count_managed()==1);
    assert(katmed_image_store_list(0,&again)==KATMED_IMAGE_OK && again.id==uploaded.id);
    assert(katmed_image_store_list(1,&again)==KATMED_IMAGE_NOT_FOUND);
    const uint32_t metadata_generation=katmed_image_store_local_generation();
    fail_image_metadata_close=true;
    assert(katmed_image_store_get_for_display(uploaded.id,&again)==KATMED_IMAGE_IO_ERROR);
    assert(!fail_image_metadata_close);
    fail_image_metadata_rewind=true;
    assert(katmed_image_store_get_for_display(uploaded.id,&again)==KATMED_IMAGE_IO_ERROR);
    assert(!fail_image_metadata_rewind);
    assert(katmed_image_store_local_generation()==metadata_generation);
    assert(katmed_image_store_get_for_display(uploaded.id,&again)==KATMED_IMAGE_OK);
    assert(again.id==uploaded.id && again.width==240 && again.height==240);
    puts("Slideshow image metadata reports transient stream failures and succeeds on retry");
    const uint32_t before_lock_failure=katmed_image_store_local_generation();
    fail_mutex=true;
    assert(katmed_image_store_free_bytes()==0);
    assert(katmed_image_store_remove(0)==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_remove(uploaded.id)==KATMED_IMAGE_UNAVAILABLE);
    assert(katmed_image_store_get(0,&again)==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_get(uploaded.id,&again)==KATMED_IMAGE_UNAVAILABLE);
    assert(katmed_image_store_get_for_display(uploaded.id,&again)==KATMED_IMAGE_UNAVAILABLE);
    assert(katmed_image_store_open_read(0,&reader,&again)==KATMED_IMAGE_BAD_ID);
    assert(katmed_image_store_open_read(uploaded.id,&reader,&again)==KATMED_IMAGE_UNAVAILABLE);
    fail_mutex=false;
    assert(katmed_image_store_local_generation()==before_lock_failure);
    assert(katmed_image_store_get(uploaded.id,&again)==KATMED_IMAGE_OK && again.id==uploaded.id);
    assert(katmed_image_store_open_read(uploaded.id,&reader,&again)==KATMED_IMAGE_OK);
    fail_mutex=true;
    got=999;
    assert(katmed_image_store_read(reader,NULL,sizeof(bytes),&got)==KATMED_IMAGE_BAD_RANGE);
    assert(got==0);
    got=999;
    assert(katmed_image_store_read(reader,bytes,sizeof(bytes),&got)==KATMED_IMAGE_UNAVAILABLE);
    assert(got==0);
    fail_mutex=false;
    assert(katmed_image_store_read(reader,bytes,sizeof(bytes),&got)==KATMED_IMAGE_OK);
    assert(got==sizeof(bytes) && !memcmp(bytes,jpeg[1],sizeof(bytes)));
    fail_image_seek=true;
    assert(katmed_image_store_seek(reader,uploaded.bytes+1u,KATMED_IMAGE_STORE_SEEK_SET)==KATMED_IMAGE_BAD_RANGE);
    assert(fail_image_seek);
    assert(katmed_image_store_seek(reader,17u,KATMED_IMAGE_STORE_SEEK_SET)==KATMED_IMAGE_IO_ERROR);
    assert(!fail_image_seek);
    assert(katmed_image_store_seek(reader,17u,KATMED_IMAGE_STORE_SEEK_SET)==KATMED_IMAGE_OK);
    assert(katmed_image_store_read(reader,bytes,sizeof(bytes),&got)==KATMED_IMAGE_OK);
    assert(got==sizeof(bytes) && !memcmp(bytes,jpeg[1]+17,sizeof(bytes)));
    puts("A valid image seek reports storage I/O failure and can be retried");
    const uint32_t reading_generation=katmed_image_store_local_generation();
    assert(katmed_image_store_remove(uploaded.id)==KATMED_IMAGE_BUSY);
    assert(katmed_image_store_local_generation()==reading_generation);
    assert(katmed_image_store_close_read(reader)==KATMED_IMAGE_OK);

    KatmedUserImageInfo retained;
    assert(katmed_image_store_upload_begin(jpeg_size[0],&upload)==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_write(upload,jpeg[0],jpeg_size[0])==KATMED_IMAGE_OK);
    assert(katmed_image_store_upload_commit(upload,&retained)==KATMED_IMAGE_OK);
    KatmedImageStoreStats page_stats;
    size_t page_count;
    assert(katmed_image_store_page(0,&again,1,&page_count,&page_stats)==KATMED_IMAGE_OK);
    assert(page_count==1 && page_stats.image_count==2);
    const uint32_t before_remove=katmed_image_store_local_generation();
    assert(page_stats.generation==before_remove);
    assert(katmed_image_store_remove(uploaded.id)==KATMED_IMAGE_OK);
    assert(katmed_image_store_local_generation()==before_remove+1);
    assert(katmed_image_store_page(0,&again,1,&page_count,&page_stats)==KATMED_IMAGE_OK);
    assert(page_count==1 && page_stats.image_count==1 && page_stats.generation==before_remove+1);
    KatmedLocalImageInventory inventory;
    assert(katmed_image_store_local_pick(uploaded.id,false,&inventory)==KATMED_IMAGE_OK);
    assert(!inventory.contains_current && inventory.count==1 && inventory.selected==retained.id);
    assert(inventory.first==retained.id);
    assert(katmed_image_store_local_pick(retained.id,false,&inventory)==KATMED_IMAGE_OK);
    assert(inventory.contains_current && inventory.selected==0 && inventory.first==retained.id);
    katmed_image_store_unmount();
    assert(katmed_image_store_mount()==KATMED_IMAGE_OK);
    assert(katmed_image_store_list(0,&again)==KATMED_IMAGE_OK && again.id==retained.id);
    assert(katmed_image_store_list(1,&again)==KATMED_IMAGE_NOT_FOUND);
    assert(katmed_image_store_get(uploaded.id,&again)==KATMED_IMAGE_NOT_FOUND);
    puts("Deleted current upload invalidates slideshow inventory and stays absent after remount");
    fail_validation=1;
    assert(katmed_image_store_import_catalog(1,0,&again)==KATMED_IMAGE_BAD_CATALOG);
    fail_validation=0;
    FILE *f=fopen("ke/user-images/keep.txt","wb");assert(f);fclose(f);
    f=fopen("ke/.render-cache.bin","wb");assert(f);fclose(f);
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_IO_ERROR);
    assert(asset_changes==1 && !exists("ke/.render-cache.bin"));
    assert(exists("ke/user-images/keep.txt"));
    assert(unlink("ke/user-images/keep.txt")==0);
    f=fopen("ke/user-images/.upload-87654321.tmp","wb");assert(f);fclose(f);
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_OK);
    assert(count_managed()==0 && !exists("ke/user-images/.upload-87654321.tmp"));
    assert_same_file("ke/factory-images/cat-00-0.jpg",jpeg[0],jpeg_size[0]);
    assert_same_file("ke/factory-images/cat-01-0.jpg",jpeg[1],jpeg_size[1]);
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_OK);
    assert(asset_changes==3);
    const char *reset_a="ke/user-images/img-12345678.jpg";
    const char *reset_b="ke/user-images/img-23456789.jpg";
    f=fopen(reset_a,"wb");assert(f);assert(fclose(f)==0);
    f=fopen(reset_b,"wb");assert(f);assert(fclose(f)==0);
    fail_directory_read_after_entry=true;
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_IO_ERROR);
    assert(!fail_directory_read_after_entry && !fail_directory_read_next);
    assert(exists(reset_a)!=exists(reset_b));
    fail_directory_close=true;
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_IO_ERROR);
    assert(!fail_directory_close && !exists(reset_a) && !exists(reset_b));
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_OK);
    puts("Reset reports directory read and close failures and completes on retry");
    f=fopen("ke/.render-cache.bin","wb");assert(f);assert(fclose(f)==0);
    fail_render_cache_unlink=true;
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_IO_ERROR);
    assert(exists("ke/.render-cache.bin"));
    fail_render_cache_unlink=false;
    assert(katmed_image_store_clear_user_data()==KATMED_IMAGE_OK);
    assert(!exists("ke/.render-cache.bin"));
    puts("Reset reports render cache deletion failure and removes it on retry");
    assert(katmed_image_store_get(standard.id,&again)==KATMED_IMAGE_OK);
    check_paged_inventory();
    katmed_image_store_unmount();
    assert(unlink("ke/factory-images/cat-00-0.jpg")==0);
    assert(unlink("ke/factory-images/cat-01-0.jpg")==0);
    assert(rmdir("ke/factory-images")==0);
    assert(rmdir("ke/user-images")==0);assert(rmdir("ke")==0);
    free(jpeg[0]);free(jpeg[1]);
    puts("shared standard/upload reads, protected IDs, no-copy references and reset retention passed");
    return 0;
}
