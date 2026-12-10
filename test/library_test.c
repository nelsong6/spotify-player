// The library: its cache files, the folder tree, its questions and the memory caches.
#include "../src/library.h"

#include "check.h"
#include "platform.h"

#include <stdio.h>

// Synthetic library data, in the cache files' forms (serde_json's compact writing).
static const char *const playlists_json =
    "[{\"Playlist\":{\"id\":\"37i9dQZF1DXcBWIGoYBM5M\",\"collaborative\":false,\"name\":\"Mine\",\"owner\":[\"Me\","
    "\"me\"],\"desc\":\"\",\"current_folder_id\":0,\"snapshot_id\":\"s1\"}},{\"Folder\":{\"name\":\"Rock\","
    "\"current_id\":0,\"target_id\":1}},{\"Playlist\":{\"id\":\"47i9dQZF1DXcBWIGoYBM5M\",\"collaborative\":true,"
    "\"name\":\"Shared\",\"owner\":[\"You\",\"you\"],\"desc\":\"\",\"current_folder_id\":1,\"snapshot_id\":\"s2\"}},"
    "{\"Playlist\":{\"id\":\"57i9dQZF1DXcBWIGoYBM5M\",\"collaborative\":false,\"name\":\"Theirs\",\"owner\":[\"You\","
    "\"you\"],\"desc\":\"\",\"current_folder_id\":1,\"snapshot_id\":\"s3\"}}]";

static const char *const saved_tracks_json =
    "{\"spotify:track:1iV5W9uYEdYUVa79Axb7Rh\":{\"id\":\"1iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"One\",\"artists\":[{\"id\":"
    "\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}],\"album\":null,\"duration\":{\"secs\":60,\"nanos\":0},"
    "\"explicit\":false},\"spotify:track:2iV5W9uYEdYUVa79Axb7Rh\":{\"id\":\"2iV5W9uYEdYUVa79Axb7Rh\","
    "\"name\":\"Two\","
    "\"artists\":[{\"id\":\"1OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Other\"}],\"album\":null,\"duration\":{\"secs\":90,"
    "\"nanos\":0},\"explicit\":true}}";

static void temp_folder(struct buf *dir) {
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-library-%llx", (unsigned long long)r);
    platform_path_join(dir, buf_str(&temp), (str){leaf, (size_t)len});
    CHECK(platform_dir_create_all(buf_str(dir), &err) == status_ok);
    buf_drop(&temp);
}

static void write_file(str dir, enum spt_file_cache key, const char *text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    spt_file_cache_path(&path, key, dir);
    struct error err;
    CHECK(platform_file_write(buf_str(&path), str_from(text), &err) == status_ok);
    buf_drop(&path);
}

static bool file_is(str dir, enum spt_file_cache key, const char *expected) {
    struct buf path, text;
    buf_init(&path, alloc_heap());
    buf_init(&text, alloc_heap());
    spt_file_cache_path(&path, key, dir);
    struct error err;
    bool same = platform_file_read(buf_str(&path), &text, &err) == status_ok &&
                str_eq(buf_str(&text), str_from(expected));
    if (!same) (void)fprintf(stderr, "  got %.*s\n", (int)text.len, text.ptr);
    buf_drop(&path);
    buf_drop(&text);
    return same;
}

static void cache_files(void) {
    struct buf dir;
    buf_init(&dir, alloc_heap());
    temp_folder(&dir);
    write_file(buf_str(&dir), spt_file_cache_playlists, playlists_json);
    write_file(buf_str(&dir), spt_file_cache_saved_tracks, saved_tracks_json);
    write_file(buf_str(&dir), spt_file_cache_followed_artists, "not json");

    struct spt_user_data data;
    spt_user_data_load(&data, buf_str(&dir), alloc_heap());
    CHECK(data.playlists.len == 4);
    CHECK(data.saved_tracks.tracks.len == 2);
    // a file that can't be read leaves its part empty
    CHECK(data.followed_artists.len == 0);

    // the questions
    CHECK(!spt_playlist_item_modifiable(&data, &data.playlists.items[0]));
    data.user.some = true;
    buf_init(&data.user.value.id.id, alloc_heap());
    buf_put(&data.user.value.id.id, STR("me"));
    CHECK(spt_playlist_item_modifiable(&data, &data.playlists.items[0]));
    CHECK(spt_playlist_item_modifiable(&data, &data.playlists.items[1]));
    CHECK(spt_playlist_item_modifiable(&data, &data.playlists.items[2]));
    CHECK(!spt_playlist_item_modifiable(&data, &data.playlists.items[3]));
    CHECK(spt_playlist_item_in_folder(&data.playlists.items[1], 0));
    CHECK(spt_playlist_item_in_folder(&data.playlists.items[2], 1));
    CHECK(spt_user_data_is_liked_uri(&data, STR("spotify:track:2iV5W9uYEdYUVa79Axb7Rh")));
    CHECK(spt_user_data_follows_playlist(&data, &data.playlists.items[3].playlist.value));

    // liking and unliking keep the map in key order
    struct spt_track liked = data.saved_tracks.tracks.items[1].value;
    liked.added_at = 0;
    struct spt_track copy = {0};
    struct buf json;
    buf_init(&json, alloc_heap());
    decl_json_write(&spt_track_decl, &liked, decl_json_compact, &json);
    struct error err;
    CHECK(decl_json_read(&spt_track_decl, buf_str(&json), &copy, alloc_heap(), &err) == status_ok);
    buf_clear(&copy.id.id);
    buf_put(&copy.id.id, STR("0iV5W9uYEdYUVa79Axb7Rh"));
    copy.added_at = 5;
    spt_user_data_save_track(&data, &copy);
    CHECK(data.saved_tracks.tracks.len == 3);
    CHECK(str_eq(buf_str(&data.saved_tracks.tracks.items[0].key), STR("spotify:track:0iV5W9uYEdYUVa79Axb7Rh")));
    const struct spt_track **by = nullptr;
    size_t n = spt_user_data_liked_by_artist(&data, STR("1OdUWJ0sBjDrqHygGUXeCF"), &by, alloc_heap());
    CHECK(n == 2 && by[0]->added_at == 5);
    if (n > 0) ALLOC_DROP(alloc_heap(), by, n);
    spt_user_data_unsave_track(&data, STR("spotify:track:0iV5W9uYEdYUVa79Axb7Rh"));
    CHECK(data.saved_tracks.tracks.len == 2);
    decl_drop(&spt_track_decl, &copy);
    buf_drop(&json);

    // stored as they were read
    CHECK(spt_user_data_store(&data, spt_file_cache_playlists, buf_str(&dir), &err) == status_ok);
    CHECK(file_is(buf_str(&dir), spt_file_cache_playlists, playlists_json));
    CHECK(spt_user_data_store(&data, spt_file_cache_saved_tracks, buf_str(&dir), &err) == status_ok);
    CHECK(file_is(buf_str(&dir), spt_file_cache_saved_tracks, saved_tracks_json));

    decl_drop(&spt_user_data_decl, &data);
    CHECK(platform_dir_remove_all(buf_str(&dir), &err) == status_ok);
    buf_drop(&dir);
}

static void folders(void) {
    const char *tree = "{\"type\":\"folder\",\"children\":[{\"type\":\"playlist\",\"uri\":\"spotify:playlist:a\"},"
                       "{\"name\":\"Sub\",\"type\":\"folder\",\"uri\":\"spotify:user:me:folder:f1\",\"children\":"
                       "[{\"type\":\"playlist\",\"uri\":\"spotify:playlist:b\"}]}]}";
    struct spt_playlist_folder_node root = {0};
    struct error err;
    CHECK(decl_json_read(&spt_playlist_folder_node_decl, str_from(tree), &root, alloc_heap(), &err) == status_ok);
    struct spt_playlist playlists[3] = {0};
    const char *ids[] = {"a", "b", "c"};
    for (size_t i = 0; i < 3; i++) {
        buf_init(&playlists[i].id.id, alloc_heap());
        buf_put(&playlists[i].id.id, str_from(ids[i]));
    }
    struct spt_user_data data = {0};
    spt_structurize(playlists, 3, root.children.items, root.children.len, &data);
    // a, the folder and its way back, b in the folder, then c at the root
    CHECK(data.playlists.len == 5);
    if (data.playlists.len == 5) {
        CHECK(data.playlists.items[0].playlist.some && data.playlists.items[0].playlist.value.current_folder_id == 0);
        CHECK(data.playlists.items[1].folder.some && data.playlists.items[1].folder.value.target_id == 1);
        CHECK(str_eq(buf_str(&data.playlists.items[2].folder.value.name), STR("\xE2\x86\x90 Sub")));
        CHECK(data.playlists.items[3].playlist.value.current_folder_id == 1);
        CHECK(str_eq(buf_str(&data.playlists.items[4].playlist.value.id.id), STR("c")));
    }
    decl_drop(&spt_user_data_decl, &data);
    decl_drop(&spt_playlist_folder_node_decl, &root);
}

static void memory_caches(void) {
    struct spt_memory_caches c;
    spt_memory_caches_init(&c, alloc_heap());
    CHECK(spt_search_begin(&c, STR("abba"), 0));
    // a second search waits for the first
    CHECK(!spt_search_begin(&c, STR("abba"), 1));
    spt_search_fail(&c, STR("abba"), 2);
    CHECK(spt_search_begin(&c, STR("abba"), 3));
    struct spt_search_results results = {0};
    spt_search_complete(&c, STR("abba"), &results, 4);
    CHECK(spt_search_results(&c, STR("abba"), 5) != nullptr);
    CHECK(!spt_search_begin(&c, STR("abba"), 6));
    // its hour runs out
    CHECK(spt_search_results(&c, STR("abba"), 4 + SPT_TTL_MS) == nullptr);

    // past capacity the oldest goes
    for (int i = 0; i < 65; i++) {
        char key[16];
        int len = snprintf(key, sizeof key, "q%d", i);
        CHECK(spt_search_begin(&c, (str){key, (size_t)len}, 10));
    }
    CHECK(c.search.len == 64);
    CHECK(spt_search_begin(&c, STR("q0"), 11));
    CHECK(!spt_search_begin(&c, STR("q64"), 11));
    spt_memory_caches_drop(&c);
}

int main(void) {
    cache_files();
    folders();
    memory_caches();
    return check_end("library_test");
}
