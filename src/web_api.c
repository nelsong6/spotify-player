// The Web API calls a PC makes (client/mod.rs), through the session's relay.
#include "web_api.h"

#include "budget.h"
#include "platform/core.h"
#include "ui.h"
#include "utils.h"
#include "yyjson.h"

DECL_DESCRIBE(spt_track_list, SPT_TRACK_LIST_FIELDS);
DECL_DESCRIBE(spt_album_list, SPT_ALBUM_LIST_FIELDS);
DECL_DESCRIBE(spt_artist_list, SPT_ARTIST_LIST_FIELDS);
DECL_DESCRIBE(spt_show_list, SPT_SHOW_LIST_FIELDS);
DECL_DESCRIBE(spt_categories, SPT_CATEGORIES_FIELDS);
DECL_DESCRIBE(spt_web_device, SPT_WEB_DEVICE_FIELDS);
DECL_DESCRIBE(spt_web_device_list, SPT_WEB_DEVICE_LIST_FIELDS);

#define WEB_PAGE_LIMIT ((size_t)50)
// The most Spotify takes for an artist's albums (more is refused with a 400), and the most ix asks for: each ten is a
// request, and it sends 10 in 30 s.
#define WEB_ALBUM_PAGE_LIMIT ((size_t)10)
#define WEB_ALBUMS_MOST ((size_t)50)
#define WEB_SONGS_AT_ONCE ((size_t)100) // by their ids, of the session's player
// The longest a page's request, or a key's, waits out a rate limit of ix's own session.
#define WEB_HELD_MS ((uint64_t)2 * 60 * 1000)

static str web_str(yyjson_val *v) {
    return yyjson_is_str(v) ? (str){yyjson_get_str(v), yyjson_get_len(v)} : (str){0};
}

// --- Requests ----------------------------------------------------------------------------------------

// A request to ix's own session, whose answer to a rate limit is a 429 with the time left (budget.h).
STATUS static enum status web_send_own(struct spt_web *w, str method, str endpoint, str path, const str *json,
                                       struct spt_relay_answer *out, struct error *err) {
    // A refusal for the rate limit is waited out as it asks, and the request sent again. What changes his library or
    // playlists waits as long as that takes; a page or a key press isn't worth more than WEB_HELD_MS, and says so.
    const bool keeps = method.len > 0 && !str_eq(method, STR("GET")) && !str_starts_with(endpoint, STR("me/player"));
    const uint64_t until = platform_timer_ms() + WEB_HELD_MS;
    enum status result = status_ok;
    for (;;) {
        result = spt_relay_send(w->relay, method, path, json, out, err);
        if (result != status_ok || out->status != 429) break;
        const uint64_t seconds = spt_web_held_s(out->has_retry_after, out->retry_after_s);
        spt_relay_answer_drop(out);
        if (!keeps && platform_timer_ms() + seconds * 1000 > until) {
            struct buf wait;
            buf_init(&wait, w->a);
            spt_ui_duration(&wait, seconds);
            error_set(err, "Spotify's rate limit holds the session's requests: %.*s left", (int)wait.len, wait.ptr);
            buf_drop(&wait);
            result = status_failed;
            break;
        }
        spt_log(spt_log_warn, "Spotify's rate limit holds /v1/%.*s; it is sent again in %llu s", (int)endpoint.len,
                endpoint.ptr, (unsigned long long)seconds);
        if (!retry_pause(w->relay->stop, seconds * 1000)) {
            error_set(err, "stopped while Spotify's rate limit held it");
            result = status_failed;
            break;
        }
    }
    return result;
}

STATUS enum status spt_web_call(struct spt_web *w, str method, str endpoint, const str *json, struct buf *out,
                                struct error *err) {
    struct buf path;
    buf_init(&path, w->a);
    buf_put(&path, STR("/v1/"));
    buf_put(&path, endpoint);
    struct spt_relay_answer answer;
    struct error why;
    enum status result = w->relay->own ? web_send_own(w, method, endpoint, buf_str(&path), json, &answer, &why)
                                       : spt_relay_send(w->relay, method, buf_str(&path), json, &answer, &why);
    buf_drop(&path);
    if (result != status_ok) {
        error_set(err, "http error: request: %s", why.text);
        return status_failed;
    }
    if (answer.status < 200 || answer.status > 299) {
        if (answer.status == 429 && answer.has_retry_after) { // the session sends nothing until then
            struct buf wait;
            buf_init(&wait, w->a);
            spt_ui_duration(&wait, answer.retry_after_s);
            error_set(err, "http error: status code 429 Too Many Requests: %.*s left", (int)wait.len, wait.ptr);
            buf_drop(&wait);
            spt_relay_answer_drop(&answer);
            return status_failed;
        }
        // Spotify's reason, in its body's error.message ("Player command failed: Restriction violated")
        yyjson_doc *doc = yyjson_read(answer.body.ptr, answer.body.len, 0);
        str said = web_str(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "error"), "message"));
        if (w->relay->own) {
            // as ix's own session passes it on: "Response status code: 403 Forbidden: Restriction violated"
            const str body = buf_str(&answer.body), head = STR("Response status code: ");
            said = str_starts_with(body, head) ? str_slice(body, head.len, body.len - head.len) : (str){0};
            const size_t colon = str_find(said, STR(": "));
            said = colon < said.len ? str_slice(said, colon + 2, said.len - colon - 2) : (str){0};
        }
        error_set(err, "http error: status code %.*s%s%.*s", (int)answer.status_line.len, answer.status_line.ptr,
                  said.len > 0 ? ": " : "", (int)said.len, said.len > 0 ? said.ptr : "");
        yyjson_doc_free(doc);
        spt_relay_answer_drop(&answer);
        return status_failed;
    }
    buf_put(out, buf_str(&answer.body));
    spt_relay_answer_drop(&answer);
    return status_ok;
}

STATUS enum status spt_web_get(struct spt_web *w, str endpoint, struct buf *out, struct error *err) {
    return spt_web_call(w, STR("GET"), endpoint, nullptr, out, err);
}

// A JSON answer: gets endpoint and parses it. The caller frees *doc.
STATUS static enum status web_json_of(struct allocator *a, spt_web_get_fn *get, void *ctx, str endpoint,
                                      yyjson_doc **doc, struct error *err) {
    struct buf body;
    buf_init(&body, a);
    enum status result = get(ctx, endpoint, &body, err);
    if (result == status_ok) {
        yyjson_read_err why;
        *doc = yyjson_read_opts(body.ptr, body.len, 0, nullptr, &why);
        if (*doc == nullptr) {
            error_set(err, "json parse error: %s at byte %zu", why.msg, why.pos);
            result = status_failed;
        }
    }
    buf_drop(&body);
    return result;
}

STATUS static enum status web_get_on(void *ctx, str endpoint, struct buf *out, struct error *err) {
    return spt_web_get(ctx, endpoint, out, err);
}

STATUS static enum status web_get_json(struct spt_web *w, str endpoint, yyjson_doc **doc, struct error *err) {
    return web_json_of(w->a, web_get_on, w, endpoint, doc, err);
}

// endpoint, then its query's next part.
static void web_query(struct buf *out, str endpoint, const char *name) {
    buf_put(out, endpoint);
    buf_put_byte(out, str_find(endpoint, STR("?")) < endpoint.len ? '&' : '?');
    buf_put(out, str_from(name));
    buf_put_byte(out, '=');
}

STATUS static enum status web_all_pages_of(struct spt_web *w, str endpoint, size_t limit, size_t count,
                                           spt_web_item_fn *each, void *ctx, struct error *err) {
    if (count == 0) count = SIZE_MAX;
    struct buf url;
    buf_init(&url, w->a);
    enum status result = status_ok;
    bool more = true;
    for (size_t offset = 0; more && offset < count; offset += limit) {
        buf_clear(&url);
        web_query(&url, endpoint, "market");
        buf_format(&url, "from_token&limit=%zu&offset=%zu", limit, offset);
        yyjson_doc *doc = nullptr;
        result = web_get_json(w, buf_str(&url), &doc, err);
        if (result != status_ok) break;
        yyjson_val *items = yyjson_obj_get(yyjson_doc_get_root(doc), "items");
        if (!yyjson_is_arr(items)) {
            error_set(err, "json parse error: a page without its items");
            result = status_failed;
            more = false;
        } else {
            more = yyjson_arr_size(items) >= limit;
            size_t at = 0, max = 0;
            yyjson_val *item = nullptr;
            yyjson_arr_foreach(items, at, max, item) {
                each(ctx, item);
            }
        }
        yyjson_doc_free(doc);
    }
    buf_drop(&url);
    return result;
}

STATUS enum status spt_web_all_pages(struct spt_web *w, str endpoint, size_t count, spt_web_item_fn *each, void *ctx,
                                     struct error *err) {
    return web_all_pages_of(w, endpoint, WEB_PAGE_LIMIT, count, each, ctx, err);
}

// --- Filling lists -----------------------------------------------------------------------------------
//
// Every decl list has the same layout, so one push serves each item type. A conversion that fails
// leaves its slot empty, and the slot is taken back: the item is left out.

static void *web_push(void *list, size_t size, size_t align, struct allocator *a) {
    struct decl_list_layout *l = list;
    return decl_list_push_(&l->a, (void *)&l->items, &l->len, &l->cap, size, align, a);
}

static void web_unpush(void *list) {
    struct decl_list_layout *l = list;
    l->len--;
}

struct web_fill {
    void *list;
    struct allocator *a;
};

static void web_each_track_item(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_track *t = web_push(f->list, sizeof *t, alignof(struct spt_track), f->a);
    if (!spt_track_from_item(item, t, f->a)) web_unpush(f->list);
}

// A playlist's items, each track with its place among them all.
struct web_placed {
    struct web_fill fill;
    size_t next;
};

static void web_each_placed(void *ctx, yyjson_val *item) {
    struct web_placed *p = ctx;
    struct web_fill *f = &p->fill;
    struct spt_track *t = web_push(f->list, sizeof *t, alignof(struct spt_track), f->a);
    if (spt_track_from_item(item, t, f->a)) t->place = p->next;
    else web_unpush(f->list);
    p->next++;
}

static void web_each_track(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_track *t = web_push(f->list, sizeof *t, alignof(struct spt_track), f->a);
    if (!spt_track_from_api(item, 0, t, f->a)) web_unpush(f->list);
}

static void web_each_playlist(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_playlist *p = web_push(f->list, sizeof *p, alignof(struct spt_playlist), f->a);
    if (!spt_playlist_from_api(item, false, p, f->a)) web_unpush(f->list);
}

static void web_each_saved_album(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_album *album = web_push(f->list, sizeof *album, alignof(struct spt_album), f->a);
    if (!spt_album_from_full(item, true, album, f->a)) web_unpush(f->list);
}

static void web_each_album(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_album *album = web_push(f->list, sizeof *album, alignof(struct spt_album), f->a);
    if (!spt_album_from_api(item, album, f->a)) web_unpush(f->list);
}

static void web_each_full_artist(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_artist *artist = web_push(f->list, sizeof *artist, alignof(struct spt_artist), f->a);
    if (!spt_artist_from_full(item, artist, f->a)) web_unpush(f->list);
}

static void web_each_show(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_show *show = web_push(f->list, sizeof *show, alignof(struct spt_show), f->a);
    if (!spt_show_from_api(item, show, f->a)) web_unpush(f->list);
}

// A SavedShow: {"added_at", "show"}.
static void web_each_saved_show(void *ctx, yyjson_val *item) {
    web_each_show(ctx, yyjson_obj_get(item, "show"));
}

static void web_each_episode(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_episode *e = web_push(f->list, sizeof *e, alignof(struct spt_episode), f->a);
    if (!spt_episode_from_api(item, e, f->a)) web_unpush(f->list);
}

static void web_each_category(void *ctx, yyjson_val *item) {
    struct web_fill *f = ctx;
    struct spt_category *c = web_push(f->list, sizeof *c, alignof(struct spt_category), f->a);
    if (!spt_category_from_api(item, c, f->a)) web_unpush(f->list);
}

// Each item of an array.
static void web_each_of(yyjson_val *array, spt_web_item_fn *each, void *ctx) {
    size_t at = 0, max = 0;
    yyjson_val *item = nullptr;
    yyjson_arr_foreach(array, at, max, item) {
        each(ctx, item);
    }
}

// --- The library -----------------------------------------------------------------------------------

STATUS enum status spt_web_current_user(struct spt_web *w, struct spt_user *out, struct error *err) {
    *out = (struct spt_user){0};
    yyjson_doc *doc = nullptr;
    if (web_get_json(w, STR("me/"), &doc, err) != status_ok) return status_failed;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *id = yyjson_obj_get(root, "id");
    enum status result = status_ok;
    if (!yyjson_is_str(id)) {
        error_set(err, "json parse error: a user without an id");
        result = status_failed;
    } else {
        buf_init(&out->id.id, w->a);
        buf_put(&out->id.id, web_str(id));
        yyjson_val *name = yyjson_obj_get(root, "display_name");
        out->display_name.some = yyjson_is_str(name);
        buf_init(&out->display_name.value, w->a);
        buf_put(&out->display_name.value, web_str(name));
    }
    yyjson_doc_free(doc);
    return result;
}

STATUS enum status spt_web_browse_categories(struct spt_web *w, struct spt_categories *out, struct error *err) {
    *out = (struct spt_categories){0};
    yyjson_doc *doc = nullptr;
    if (web_get_json(w, STR("browse/categories?locale=EN&limit=50"), &doc, err) != status_ok) return status_failed;
    yyjson_val *items = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "categories"), "items");
    web_each_of(items, web_each_category, &(struct web_fill){&out->items, w->a});
    yyjson_doc_free(doc);
    return status_ok;
}

STATUS enum status spt_web_browse_category_playlists(struct spt_web *w, str category_id, struct spt_playlist_list *out,
                                                     struct error *err) {
    *out = (struct spt_playlist_list){0};
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_format(&endpoint, "browse/categories/%.*s/playlists?limit=50", (int)category_id.len, category_id.ptr);
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) return result;
    // items that aren't playlists (Spotify sends null for some) are left out
    yyjson_val *items = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "playlists"), "items");
    web_each_of(items, web_each_playlist, &(struct web_fill){&out->items, w->a});
    yyjson_doc_free(doc);
    return status_ok;
}

STATUS enum status spt_web_devices(struct spt_web *w, struct spt_web_device_list *out, struct error *err) {
    *out = (struct spt_web_device_list){0};
    yyjson_doc *doc = nullptr;
    if (web_get_json(w, STR("me/player/devices"), &doc, err) != status_ok) return status_failed;
    size_t at = 0, max = 0;
    yyjson_val *device = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "devices"), at, max, device) {
        yyjson_val *id = yyjson_obj_get(device, "id");
        if (!yyjson_is_str(id)) continue;
        struct spt_web_device *d = DECL_PUSH(out->items, w->a);
        buf_init(&d->id, w->a);
        buf_put(&d->id, web_str(id));
        buf_init(&d->name, w->a);
        buf_put(&d->name, web_str(yyjson_obj_get(device, "name")));
    }
    yyjson_doc_free(doc);
    return status_ok;
}

STATUS enum status spt_web_find_device(struct spt_web *w, str session_name, struct buf *id, bool *found,
                                       struct error *err) {
    *found = false;
    struct spt_web_device_list devices;
    if (spt_web_devices(w, &devices, err) != status_ok) return status_failed;
    for (size_t i = 0; i < devices.items.len && !*found; i++) {
        if (!str_eq(buf_str(&devices.items.items[i].name), session_name)) continue;
        buf_put(id, buf_str(&devices.items.items[i].id));
        *found = true;
    }
    decl_drop(&spt_web_device_list_decl, &devices);
    return status_ok;
}

STATUS enum status spt_web_saved_tracks(struct spt_web *w, struct spt_track_list *out, struct error *err) {
    *out = (struct spt_track_list){0};
    // the count isn't known beforehand
    enum status result =
        spt_web_all_pages(w, STR("me/tracks"), 0, web_each_track_item, &(struct web_fill){&out->items, w->a}, err);
    if (result != status_ok) decl_drop(&spt_track_list_decl, out);
    return result;
}

STATUS enum status spt_web_liked_page(struct spt_web *w, size_t from, struct spt_liked_page *out, struct error *err) {
    *out = (struct spt_liked_page){0};
    struct buf url;
    buf_init(&url, w->a);
    buf_format(&url, "me/tracks?market=from_token&limit=%zu&offset=%zu", WEB_PAGE_LIMIT, from);
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&url), &doc, err);
    buf_drop(&url);
    if (result != status_ok) return result;
    yyjson_val *root = yyjson_doc_get_root(doc), *items = yyjson_obj_get(root, "items");
    yyjson_val *total = yyjson_obj_get(root, "total");
    if (yyjson_is_arr(items) && yyjson_is_uint(total)) {
        const size_t size = yyjson_arr_size(items);
        web_each_of(items, web_each_track_item, &(struct web_fill){&out->tracks.items, w->a});
        out->left_out = size - out->tracks.items.len;
        out->total = (size_t)yyjson_get_uint(total);
        out->last = size == 0 || from + size >= out->total;
    } else {
        error_set(err, "json parse error: a page without its items or their total");
        result = status_failed;
    }
    yyjson_doc_free(doc);
    return result;
}

STATUS enum status spt_web_recently_played(struct spt_web *w, struct spt_track_list *out, struct error *err) {
    *out = (struct spt_track_list){0};
    yyjson_doc *doc = nullptr;
    if (web_get_json(w, STR("me/player/recently-played?limit=50"), &doc, err) != status_ok) return status_failed;
    size_t at = 0, max = 0;
    yyjson_val *play = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "items"), at, max, play) {
        yyjson_val *track = yyjson_obj_get(play, "track");
        str name = web_str(yyjson_obj_get(track, "name"));
        bool seen = false;
        for (size_t i = 0; i < out->items.len && !seen; i++) seen = str_eq(buf_str(&out->items.items[i].name), name);
        if (!seen) web_each_track(&(struct web_fill){&out->items, w->a}, track);
    }
    yyjson_doc_free(doc);
    return status_ok;
}

STATUS enum status spt_web_top_tracks(struct spt_web *w, size_t limit, struct spt_track_list *out, struct error *err) {
    *out = (struct spt_track_list){0};
    if (limit == 0) return status_ok;
    enum status result =
        spt_web_all_pages(w, STR("me/top/tracks"), limit, web_each_track, &(struct web_fill){&out->items, w->a}, err);
    if (result != status_ok) decl_drop(&spt_track_list_decl, out);
    return result;
}

STATUS enum status spt_web_playlists(struct spt_web *w, struct spt_playlist_list *out, struct error *err) {
    *out = (struct spt_playlist_list){0};
    enum status result = spt_web_all_pages(w, STR("me/playlists"), 0, web_each_playlist,
                                           &(struct web_fill){&out->items, w->a}, err);
    if (result != status_ok) decl_drop(&spt_playlist_list_decl, out);
    return result;
}

STATUS enum status spt_web_followed_artists(struct spt_web *w, struct spt_artist_list *out, struct error *err) {
    *out = (struct spt_artist_list){0};
    // cursor-based: each page names the next
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_put(&endpoint, STR("me/following?type=artist&limit=50"));
    enum status result = status_ok;
    for (;;) {
        yyjson_doc *doc = nullptr;
        result = web_get_json(w, buf_str(&endpoint), &doc, err);
        if (result != status_ok) break;
        yyjson_val *page = yyjson_obj_get(yyjson_doc_get_root(doc), "artists");
        web_each_of(yyjson_obj_get(page, "items"), web_each_full_artist, &(struct web_fill){&out->items, w->a});
        yyjson_val *next = yyjson_obj_get(page, "next");
        bool more = yyjson_is_str(next);
        if (more) {
            str url = web_str(next);
            size_t at = str_find(url, STR("/v1/"));
            buf_clear(&endpoint);
            buf_put(&endpoint, at < url.len ? str_slice(url, at + 4, url.len) : url);
        }
        yyjson_doc_free(doc);
        if (!more) break;
    }
    buf_drop(&endpoint);
    if (result != status_ok) decl_drop(&spt_artist_list_decl, out);
    return result;
}

STATUS enum status spt_web_saved_albums(struct spt_web *w, struct spt_album_list *out, struct error *err) {
    *out = (struct spt_album_list){0};
    enum status result = spt_web_all_pages(w, STR("me/albums"), 0, web_each_saved_album,
                                           &(struct web_fill){&out->items, w->a}, err);
    if (result != status_ok) decl_drop(&spt_album_list_decl, out);
    return result;
}

STATUS enum status spt_web_saved_shows(struct spt_web *w, struct spt_show_list *out, struct error *err) {
    *out = (struct spt_show_list){0};
    enum status result =
        spt_web_all_pages(w, STR("me/shows"), 0, web_each_saved_show, &(struct web_fill){&out->items, w->a}, err);
    if (result != status_ok) decl_drop(&spt_show_list_decl, out);
    return result;
}

static int web_album_priority(const struct spt_album *album) {
    return album->typ.some ? (int)album->typ.value : 4;
}

void spt_artist_albums_order(struct spt_album_list *albums, bool by_type) {
    struct spt_album *items = albums->items.items;
    // stable insertion sorts, as Rust's sort_by is stable: newest first, then by type
    for (size_t i = 1; i < albums->items.len; i++) {
        struct spt_album moving = items[i];
        size_t j = i;
        while (j > 0 && str_compare(buf_str(&items[j - 1].release_date), buf_str(&moving.release_date)) < 0) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = moving;
    }
    if (!by_type) return;
    for (size_t i = 1; i < albums->items.len; i++) {
        struct spt_album moving = items[i];
        size_t j = i;
        while (j > 0 && web_album_priority(&items[j - 1]) > web_album_priority(&moving)) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = moving;
    }
}

STATUS enum status spt_web_artist_albums(struct spt_web *w, str artist_id, bool by_type, struct spt_album_list *out,
                                         struct error *err) {
    *out = (struct spt_album_list){0};
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_format(&endpoint, "artists/%.*s/albums?include_groups=album,single", (int)artist_id.len, artist_id.ptr);
    enum status result = web_all_pages_of(w, buf_str(&endpoint), WEB_ALBUM_PAGE_LIMIT, WEB_ALBUMS_MOST, web_each_album,
                                          &(struct web_fill){&out->items, w->a}, err);
    buf_drop(&endpoint);
    if (result != status_ok) {
        decl_drop(&spt_album_list_decl, out);
        return result;
    }
    spt_artist_albums_order(out, by_type);
    return status_ok;
}

// --- Contexts and items ----------------------------------------------------------------------------

STATUS enum status spt_web_track(struct spt_web *w, str track_id, struct spt_track *out, struct error *err) {
    *out = (struct spt_track){0};
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_format(&endpoint, "tracks/%.*s?market=from_token", (int)track_id.len, track_id.ptr);
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) return result;
    if (!spt_track_from_api(yyjson_doc_get_root(doc), 0, out, w->a)) {
        error_set(err, "convert FullTrack into Track");
        result = status_failed;
    }
    yyjson_doc_free(doc);
    return result;
}

// The context's item total in a field of the root (a Page's "total").
static size_t web_total(yyjson_doc *doc, const char *page) {
    yyjson_val *total = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), page), "total");
    return yyjson_is_uint(total) ? (size_t)yyjson_get_uint(total) : 0;
}

static void web_context_init(struct spt_context *out, enum spt_context_kind kind) {
    *out = (struct spt_context){.kind = kind};
}

// endpoint with the id: "playlists/<id>".
static void web_endpoint(struct buf *out, const char *before, str id, const char *after) {
    buf_format(out, "%s%.*s%s", before, (int)id.len, id.ptr, after);
}

// Songs by their ids in one request, each pushed onto list; an empty id is passed over.
STATUS static enum status web_tracks(struct spt_web *w, const struct buf *ids, size_t count, void *list,
                                     struct error *err) {
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_put(&endpoint, STR(SPT_TRACKS_AT_ONCE));
    size_t asked = 0;
    for (size_t i = 0; i < count; i++) {
        if (ids[i].len == 0) continue;
        if (asked++ > 0) buf_put_byte(&endpoint, ',');
        buf_put(&endpoint, buf_str(&ids[i]));
    }
    yyjson_doc *doc = nullptr;
    const enum status result = asked > 0 ? web_get_json(w, buf_str(&endpoint), &doc, err) : status_ok;
    buf_drop(&endpoint);
    if (doc == nullptr) return result;
    web_each_of(yyjson_obj_get(yyjson_doc_get_root(doc), "tracks"), web_each_track, &(struct web_fill){list, w->a});
    yyjson_doc_free(doc);
    return status_ok;
}

static void web_text_set(struct buf *b, str value, struct allocator *a) {
    buf_init(b, a);
    buf_put(b, value);
}

// The songs of a list that isn't the account's own: Spotify's Web API gives an app of one's own only its name (since 2026),
// and of Spotify's own lists nothing (!named: the name is the player's too). The session's player gets them as it does to
// play the list.
STATUS static enum status web_list_of_player(struct spt_web *w, str playlist_id, bool named, struct spt_context *out,
                                             struct error *err) {
    struct spt_list_songs songs;
    if (spt_relay_list(w->relay, playlist_id, &songs, err) != status_ok) return status_failed;
    if (!named) {
        struct spt_playlist *list = &out->playlist;
        web_text_set(&list->id.id, playlist_id, w->a);
        web_text_set(&list->name, songs.name.len > 0 ? buf_str(&songs.name) : playlist_id, w->a);
        web_text_set(&list->owner.name, buf_str(&songs.owner), w->a);
        web_text_set(&list->owner.id.id, buf_str(&songs.owner), w->a);
    }
    enum status result = status_ok;
    for (size_t i = 0; i < songs.ids.len && result == status_ok; i += WEB_SONGS_AT_ONCE) {
        const size_t left = songs.ids.len - i, count = left < WEB_SONGS_AT_ONCE ? left : WEB_SONGS_AT_ONCE;
        size_t t = out->tracks.len;
        result = web_tracks(w, &songs.ids.items[i], count, &out->tracks, err);
        // each with its place among them all: they come in their order, without those Spotify has no details of
        for (size_t place = i; place < i + count && t < out->tracks.len; place++) {
            struct spt_track *track = &out->tracks.items[t];
            if (!str_eq(buf_str(&songs.ids.items[place]), buf_str(&track->id.id))) continue;
            track->place = place;
            t++;
        }
    }
    decl_drop(&spt_list_songs_decl, &songs);
    return result;
}

// Whether Spotify refused a request itself: what it asks for isn't there, or isn't given to an app of one's own.
static bool web_refused(const struct error *err) {
    const str said = error_text(err);
    return str_starts_with(said, STR("http error: status code 403")) ||
           str_starts_with(said, STR("http error: status code 404"));
}

STATUS enum status spt_web_playlist_context(struct spt_web *w, str playlist_id, struct spt_context *out,
                                            struct error *err) {
    web_context_init(out, spt_context_playlist);
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    web_endpoint(&endpoint, "playlists/", playlist_id, "?market=from_token");
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    bool named = false, whole = false; // what the Web API gave of it
    if (result == status_ok) {
        yyjson_val *root = yyjson_doc_get_root(doc);
        named = spt_playlist_from_api(root, true, &out->playlist, w->a);
        const size_t total = web_total(doc, "items");
        const bool songs = yyjson_is_obj(yyjson_obj_get(root, "items")) ||
                           yyjson_is_obj(yyjson_obj_get(root, "tracks")); // its older name
        yyjson_doc_free(doc);
        if (!named) {
            error_set(err, "json parse error: not a playlist");
            result = status_failed;
        } else if (songs) {
            buf_clear(&endpoint);
            web_endpoint(&endpoint, "playlists/", playlist_id, "/items");
            result = spt_web_all_pages(w, buf_str(&endpoint), total, web_each_placed,
                                       &(struct web_placed){.fill = {&out->tracks, w->a}}, err);
            whole = result == status_ok;
        }
    }
    buf_drop(&endpoint);
    if (!whole && out->tracks.len == 0 && (result == status_ok || web_refused(err))) {
        struct error why;
        const enum status player = web_list_of_player(w, playlist_id, named, out, &why);
        if (player != status_ok && result == status_ok) *err = why;
        else if (player != status_ok) spt_log(spt_log_warn, "The player doesn't get a list either: %s", why.text);
        result = player;
    }
    if (result != status_ok) decl_drop(&spt_context_decl, out);
    return result;
}

// A copy of an album, for each of its tracks.
static void web_album_copy(const struct spt_album *album, struct spt_album *out, struct allocator *a) {
    struct buf json;
    buf_init(&json, a);
    decl_json_write(&spt_album_decl, album, decl_json_compact, &json);
    struct error err;
    if (decl_json_read(&spt_album_decl, buf_str(&json), out, a, &err) != status_ok) fault("an album didn't copy");
    buf_drop(&json);
}

STATUS enum status spt_web_album_context(struct spt_web *w, str album_id, struct spt_context *out, struct error *err) {
    web_context_init(out, spt_context_album);
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    web_endpoint(&endpoint, "albums/", album_id, "?market=from_token");
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    if (result == status_ok) {
        if (!spt_album_from_full(yyjson_doc_get_root(doc), false, &out->album, w->a)) {
            error_set(err, "json parse error: not an album");
            result = status_failed;
        }
        size_t total = web_total(doc, "tracks");
        yyjson_doc_free(doc);
        if (result == status_ok) {
            buf_clear(&endpoint);
            web_endpoint(&endpoint, "albums/", album_id, "/tracks");
            result = spt_web_all_pages(w, buf_str(&endpoint), total, web_each_track,
                                       &(struct web_fill){&out->tracks, w->a}, err);
        }
    }
    buf_drop(&endpoint);
    if (result != status_ok) {
        decl_drop(&spt_context_decl, out);
        return result;
    }
    for (size_t i = 0; i < out->tracks.len; i++) {
        struct spt_track *track = &out->tracks.items[i];
        if (track->album.some) decl_drop(&spt_album_decl, &track->album.value);
        track->album.some = true;
        web_album_copy(&out->album, &track->album.value, w->a);
    }
    return status_ok;
}

struct web_artist_songs {
    struct web_fill fill;
    str artist_id;
};

// A track found by the artist's name, if it is this artist's: another may have the same name.
static void web_each_artist_song(void *ctx, yyjson_val *item) {
    struct web_artist_songs *s = ctx;
    size_t at = 0, max = 0;
    yyjson_val *artist = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(item, "artists"), at, max, artist) {
        if (str_eq(web_str(yyjson_obj_get(artist, "id")), s->artist_id)) {
            web_each_track(&s->fill, item);
            return;
        }
    }
}

// The artist's songs, in the order Spotify finds them, where the player's own metadata has none: it took the artists' top
// tracks from an app of one's own (its Web API changes of February 2026), so they are what the search has under the name.
STATUS static enum status web_artist_songs(struct spt_web *w, struct spt_context *out, struct error *err) {
    struct buf query, endpoint;
    buf_init(&query, w->a);
    buf_init(&endpoint, w->a);
    buf_format(&query, "artist:%.*s", (int)out->artist.name.len, out->artist.name.ptr);
    buf_put(&endpoint, STR("search?q="));
    spt_form_encode(&endpoint, buf_str(&query));
    buf_put(&endpoint, STR("&type=track&limit=10"));
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    if (result == status_ok) {
        web_each_of(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "tracks"), "items"), web_each_artist_song,
                    &(struct web_artist_songs){{&out->tracks, w->a}, buf_str(&out->artist.id.id)});
        yyjson_doc_free(doc);
    }
    buf_drop(&endpoint);
    buf_drop(&query);
    return result;
}

// The list's items moved into the context's.
static void web_context_albums(struct spt_context *out, const struct spt_album_list *albums) {
    out->albums.a = albums->items.a;
    out->albums.items = albums->items.items;
    out->albums.len = albums->items.len;
    out->albums.cap = albums->items.cap;
}

// The page from the player's own metadata, which the session asks for: whole, at once, and none of the requests Spotify
// counts. Fails when that has nothing of the artist's.
STATUS static enum status web_artist_of_player(struct spt_web *w, str artist_id, bool by_type, struct spt_context *out,
                                               struct error *err) {
    struct buf json;
    buf_init(&json, w->a);
    enum status result = spt_relay_artist(w->relay, artist_id, &json, err);
    yyjson_doc *doc = result == status_ok ? yyjson_read(json.ptr, json.len, 0) : nullptr;
    yyjson_val *root = yyjson_doc_get_root(doc), *artist = yyjson_obj_get(root, "artist");
    if (result == status_ok && !spt_artist_from_full(artist, &out->artist, w->a)) {
        error_set(err, "the answer isn't an artist's");
        result = status_failed;
    }
    if (result == status_ok) {
        web_each_of(yyjson_obj_get(yyjson_obj_get(root, "top"), "tracks"), web_each_track,
                    &(struct web_fill){&out->tracks, w->a});
        web_each_of(yyjson_obj_get(artist, "related_artists"), web_each_full_artist,
                    &(struct web_fill){&out->related_artists, w->a});
        struct spt_album_list albums = {0};
        web_each_of(yyjson_obj_get(artist, "albums"), web_each_album, &(struct web_fill){&albums.items, w->a});
        spt_artist_albums_order(&albums, by_type);
        web_context_albums(out, &albums);
        if (out->albums.len == 0 && out->tracks.len == 0) {
            error_set(err, "it has neither songs nor albums");
            result = status_failed;
        }
    }
    yyjson_doc_free(doc);
    buf_drop(&json);
    return result;
}

STATUS enum status spt_web_artist_context(struct spt_web *w, str artist_id, bool by_type, struct spt_context *out,
                                          struct error *err) {
    web_context_init(out, spt_context_artist);
    struct error why;
    if (web_artist_of_player(w, artist_id, by_type, out, &why) == status_ok) {
        if (out->tracks.len == 0 && web_artist_songs(w, out, &why) != status_ok) {
            spt_log(spt_log_warn, "An artist's songs didn't come: %s", why.text);
        }
        return status_ok;
    }
    spt_log(spt_log_warn, "The Web API is asked for an artist's page: %s", why.text);
    decl_drop(&spt_context_decl, out);
    web_context_init(out, spt_context_artist);
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    web_endpoint(&endpoint, "artists/", artist_id, "");
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    if (result == status_ok) {
        if (!spt_artist_from_full(yyjson_doc_get_root(doc), &out->artist, w->a)) {
            error_set(err, "json parse error: not an artist");
            result = status_failed;
        }
        yyjson_doc_free(doc);
    }
    if (result == status_ok) result = web_artist_songs(w, out, err);
    if (result == status_ok) {
        // Spotify no longer answers this for most apps: an artist without related artists then
        buf_clear(&endpoint);
        web_endpoint(&endpoint, "artists/", artist_id, "/related-artists");
        struct error ignored;
        if (web_get_json(w, buf_str(&endpoint), &doc, &ignored) == status_ok) {
            web_each_of(yyjson_obj_get(yyjson_doc_get_root(doc), "artists"), web_each_full_artist,
                        &(struct web_fill){&out->related_artists, w->a});
            yyjson_doc_free(doc);
        }
        struct spt_album_list albums;
        result = spt_web_artist_albums(w, artist_id, by_type, &albums, err);
        if (result == status_ok) web_context_albums(out, &albums);
    }
    buf_drop(&endpoint);
    if (result != status_ok) decl_drop(&spt_context_decl, out);
    return result;
}

STATUS enum status spt_web_show_context(struct spt_web *w, str show_id, struct spt_context *out, struct error *err) {
    web_context_init(out, spt_context_show);
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    web_endpoint(&endpoint, "shows/", show_id, "");
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    if (result == status_ok) {
        if (!spt_show_from_api(yyjson_doc_get_root(doc), &out->show, w->a)) {
            error_set(err, "json parse error: not a show");
            result = status_failed;
        }
        size_t total = web_total(doc, "episodes");
        yyjson_doc_free(doc);
        if (result == status_ok) {
            buf_clear(&endpoint);
            web_endpoint(&endpoint, "shows/", show_id, "/episodes");
            result = spt_web_all_pages(w, buf_str(&endpoint), total, web_each_episode,
                                       &(struct web_fill){&out->episodes, w->a}, err);
        }
    }
    buf_drop(&endpoint);
    if (result != status_ok) decl_drop(&spt_context_decl, out);
    return result;
}

STATUS enum status spt_web_search(struct spt_web *w, str query, struct spt_search_results *out, struct error *err) {
    *out = (struct spt_search_results){0};
    struct buf endpoint;
    buf_init(&endpoint, w->a);
    buf_put(&endpoint, STR("search?q="));
    spt_form_encode(&endpoint, query);
    buf_put(&endpoint, STR("&type="));
    spt_form_encode(&endpoint, STR("track,artist,album,playlist,show,episode"));
    buf_put(&endpoint, STR("&limit=10"));
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) return result;
    yyjson_val *root = yyjson_doc_get_root(doc);
    static const struct {
        const char *key;
        spt_web_item_fn *each;
    } sections[] = {
        {"tracks", web_each_track},   {"artists", web_each_full_artist}, {"albums", web_each_album},
        {"playlists", web_each_playlist}, {"shows", web_each_show},        {"episodes", web_each_episode},
    };
    void *lists[] = {&out->tracks, &out->artists, &out->albums, &out->playlists, &out->shows, &out->episodes};
    for (size_t i = 0; i < sizeof sections / sizeof sections[0]; i++) {
        yyjson_val *items = yyjson_obj_get(yyjson_obj_get(root, sections[i].key), "items");
        web_each_of(items, sections[i].each, &(struct web_fill){lists[i], w->a});
    }
    yyjson_doc_free(doc);
    return status_ok;
}

// A random number below n (n > 0).
static uint64_t web_random_below(uint64_t n) {
    uint64_t r = 0;
    struct error err;
    if (platform_random(&r, sizeof r, &err) != status_ok) r = platform_timer_ms();
    return r % n;
}

STATUS enum status spt_web_random_playlist_track(struct spt_web *w, str playlist_id, struct spt_track *out,
                                                 struct error *err) {
    return spt_random_playlist_track(w->a, web_get_on, w, playlist_id, out, err);
}

STATUS enum status spt_random_playlist_track(struct allocator *a, spt_web_get_fn *get, void *ctx, str playlist_id,
                                             struct spt_track *out, struct error *err) {
    *out = (struct spt_track){0};
    struct buf endpoint;
    buf_init(&endpoint, a);
    web_endpoint(&endpoint, "playlists/", playlist_id, "/items?limit=1&offset=0");
    yyjson_doc *doc = nullptr;
    enum status result = web_json_of(a, get, ctx, buf_str(&endpoint), &doc, err);
    uint64_t total = 0;
    if (result == status_ok) {
        yyjson_val *t = yyjson_obj_get(yyjson_doc_get_root(doc), "total");
        total = yyjson_is_uint(t) ? yyjson_get_uint(t) : 0;
        yyjson_doc_free(doc);
        if (total == 0) {
            error_set(err, "playlist spotify:playlist:%.*s has no tracks", (int)playlist_id.len, playlist_id.ptr);
            result = status_failed;
        }
    }
    bool found = false;
    // an item that is no track (an episode or a local file) gets another try
    for (int tries = 0; tries < 5 && result == status_ok && !found; tries++) {
        buf_clear(&endpoint);
        web_endpoint(&endpoint, "playlists/", playlist_id, "/items?limit=1&offset=");
        buf_format(&endpoint, "%llu", (unsigned long long)web_random_below(total));
        result = web_json_of(a, get, ctx, buf_str(&endpoint), &doc, err);
        if (result != status_ok) break;
        size_t at = 0, max = 0;
        yyjson_val *item = nullptr;
        yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "items"), at, max, item) {
            if (!found && spt_track_from_item(item, out, a)) found = true;
        }
        yyjson_doc_free(doc);
    }
    buf_drop(&endpoint);
    if (result == status_ok && !found) {
        error_set(err, "found no track in playlist spotify:playlist:%.*s", (int)playlist_id.len, playlist_id.ptr);
        result = status_failed;
    }
    return result;
}

static bool web_same_artists(const struct spt_track *x, const struct spt_track *y) {
    if (x->artists.len != y->artists.len) return false;
    for (size_t i = 0; i < x->artists.len; i++) {
        if (!str_eq(buf_str(&x->artists.items[i].id.id), buf_str(&y->artists.items[i].id.id))) return false;
    }
    return true;
}

void spt_move_seed_track_to_front(struct spt_track_list *tracks, struct spt_track *seed) {
    size_t kept = 0;
    for (size_t i = 0; i < tracks->items.len; i++) {
        struct spt_track *t = &tracks->items.items[i];
        bool same = str_eq(buf_str(&t->id.id), buf_str(&seed->id.id)) ||
                    (str_eq(buf_str(&t->name), buf_str(&seed->name)) && web_same_artists(t, seed));
        if (same) {
            decl_drop(&spt_track_decl, t);
        } else {
            tracks->items.items[kept++] = *t;
        }
    }
    tracks->items.len = kept;
    struct allocator *a = tracks->items.a != nullptr ? tracks->items.a : alloc_heap();
    (void)DECL_PUSH(tracks->items, a);
    memmove(&tracks->items.items[1], &tracks->items.items[0], kept * sizeof tracks->items.items[0]);
    tracks->items.items[0] = *seed;
    *seed = (struct spt_track){0};
}

void spt_tracks_read(yyjson_val *root, struct spt_track_list *out, struct allocator *a) {
    web_each_of(yyjson_obj_get(root, "tracks"), web_each_track, &(struct web_fill){&out->items, a});
}

STATUS enum status spt_web_radio_tracks(struct spt_web *w, str seed_uri, struct spt_track_list *out,
                                        struct error *err) {
    *out = (struct spt_track_list){0};
    struct spt_radio_ids ids;
    if (spt_relay_radio(w->relay, seed_uri, &ids, err) != status_ok) return status_failed;
    for (size_t i = 0; i < ids.ids.len; i++) {
        if (!spt_id_is_valid(spt_id_track, buf_str(&ids.ids.items[i]))) {
            error_set(err, "invalid id: %.*s", (int)ids.ids.items[i].len, ids.ids.items[i].ptr);
            decl_drop(&spt_radio_ids_decl, &ids);
            return status_failed;
        }
    }
    struct error refused;
    const size_t count = ids.ids.len;
    const bool at_once = count > 0 && web_tracks(w, ids.ids.items, count, &out->items, &refused) == status_ok;
    // else one request a track, in the radio's order: those that fail are left out
    for (size_t i = 0; !at_once && i < ids.ids.len; i++) {
        str id = buf_str(&ids.ids.items[i]);
        struct spt_track track;
        struct error why;
        if (spt_web_track(w, id, &track, &why) != status_ok) {
            spt_log(spt_log_warn, "Failed to fetch radio track spotify:track:%.*s: %s", (int)id.len, id.ptr, why.text);
            continue;
        }
        *DECL_PUSH(out->items, w->a) = track;
    }
    decl_drop(&spt_radio_ids_decl, &ids);
    // track-seeded radios in Spotify's own apps start with the seed itself
    str type = {0}, seed_id = {0};
    if (spt_uri_split(seed_uri, &type, &seed_id) && str_eq(type, STR("track")) &&
        spt_id_is_valid(spt_id_track, seed_id)) {
        struct spt_track seed;
        struct error why;
        if (spt_web_track(w, seed_id, &seed, &why) == status_ok) {
            spt_move_seed_track_to_front(out, &seed);
        } else {
            spt_log(spt_log_warn, "Failed to fetch track radio seed %.*s: %s", (int)seed_uri.len, seed_uri.ptr,
                    why.text);
        }
    }
    return status_ok;
}

// --- The player ------------------------------------------------------------------------------------

// endpoint with the device (append_device_id).
static void web_device(struct buf *out, const str *device_id) {
    if (device_id == nullptr) return;
    buf_put_byte(out, str_find(buf_str(out), STR("?")) < out->len ? '&' : '?');
    buf_put(out, STR("device_id="));
    buf_put(out, *device_id);
}

// A player call: method to endpoint (with the device) and body ("{}" when nullptr).
STATUS static enum status web_player(struct spt_web *w, str method, struct buf *endpoint, const str *device_id,
                                     const str *body, struct error *err) {
    web_device(endpoint, device_id);
    str empty = STR("{}");
    struct buf answer;
    buf_init(&answer, w->a);
    enum status result = spt_web_call(w, method, buf_str(endpoint), body != nullptr ? body : &empty, &answer, err);
    buf_drop(&answer);
    buf_drop(endpoint);
    return result;
}

STATUS enum status spt_web_start_body(const struct spt_playback_start *p, struct buf *body, struct error *err) {
    if (!p->is_uris && spt_context_id_kind(&p->context) == spt_context_tracks) {
        error_set(err, "`StartPlayback` request for `tracks` context is not supported");
        return status_failed;
    }
    struct decl_json_writer j;
    decl_json_writer_init(&j, body, decl_json_compact);
    decl_json_object_begin(&j);
    if (p->is_uris) {
        decl_json_key(&j, STR("uris"));
        decl_json_array_begin(&j);
        for (size_t i = 0; i < p->uris.len; i++) decl_json_string(&j, buf_str(&p->uris.items[i]));
        decl_json_array_end(&j);
    } else {
        struct buf uri;
        buf_init(&uri, body->a);
        spt_context_id_uri(&uri, &p->context);
        decl_json_key(&j, STR("context_uri"));
        decl_json_string(&j, buf_str(&uri));
        buf_drop(&uri);
    }
    if (p->offset.some) {
        decl_json_key(&j, STR("offset"));
        decl_json_object_begin(&j);
        decl_json_key(&j, STR("uri"));
        decl_json_string(&j, buf_str(&p->offset.value));
        decl_json_object_end(&j);
    }
    decl_json_object_end(&j);
    return status_ok;
}

STATUS enum status spt_web_start_playback(struct spt_web *w, const struct spt_playback_start *p, const str *device_id,
                                          struct error *err) {
    struct buf body;
    buf_init(&body, w->a);
    enum status result = spt_web_start_body(p, &body, err);
    if (result == status_ok) {
        struct buf endpoint;
        buf_init(&endpoint, w->a);
        buf_put(&endpoint, STR("me/player/play"));
        const str json = buf_str(&body);
        result = web_player(w, STR("PUT"), &endpoint, device_id, &json, err);
    }
    buf_drop(&body);
    return result;
}

static struct buf web_endpoint_text(struct spt_web *w, const char *text) {
    struct buf b;
    buf_init(&b, w->a);
    buf_put(&b, str_from(text));
    return b;
}

STATUS enum status spt_web_resume(struct spt_web *w, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/play");
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_pause(struct spt_web *w, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/pause");
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_next(struct spt_web *w, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/next");
    return web_player(w, STR("POST"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_previous(struct spt_web *w, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/previous");
    return web_player(w, STR("POST"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_seek(struct spt_web *w, int64_t position_ms, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/seek?position_ms=");
    buf_format(&e, "%lld", (long long)position_ms);
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_repeat(struct spt_web *w, enum spt_repeat_state state, const str *device_id,
                                  struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/repeat?state=");
    buf_put(&e, spt_repeat_state_decl.words[state]);
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_shuffle(struct spt_web *w, bool state, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, state ? "me/player/shuffle?state=true" : "me/player/shuffle?state=false");
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_volume(struct spt_web *w, uint8_t percent, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/volume?volume_percent=");
    buf_format(&e, "%u", (unsigned)percent);
    return web_player(w, STR("PUT"), &e, device_id, nullptr, err);
}

STATUS enum status spt_web_add_to_queue(struct spt_web *w, str uri, const str *device_id, struct error *err) {
    struct buf e = web_endpoint_text(w, "me/player/queue?uri=");
    buf_put(&e, uri);
    return web_player(w, STR("POST"), &e, device_id, nullptr, err);
}

// --- Playlists and the library ---------------------------------------------------------------------

STATUS enum status spt_web_playlist_remove(struct spt_web *w, str playlist_id, str uri, struct error *err) {
    struct buf body;
    buf_init(&body, w->a);
    struct decl_json_writer j;
    decl_json_writer_init(&j, &body, decl_json_compact);
    decl_json_object_begin(&j);
    decl_json_key(&j, STR("items"));
    decl_json_array_begin(&j);
    decl_json_object_begin(&j);
    decl_json_key(&j, STR("uri"));
    decl_json_string(&j, uri);
    decl_json_object_end(&j);
    decl_json_array_end(&j);
    decl_json_object_end(&j);
    struct buf e;
    buf_init(&e, w->a);
    web_endpoint(&e, "playlists/", playlist_id, "/items");
    str json = buf_str(&body);
    enum status result = web_player(w, STR("DELETE"), &e, nullptr, &json, err);
    buf_drop(&body);
    return result;
}

struct web_look {
    str uri;
    bool found;
};

// A playlist's item, whether it is the one looked for: as it plays here, or as it was added (linked_from).
static void web_each_look(void *ctx, yyjson_val *item) {
    struct web_look *look = ctx;
    yyjson_val *track = yyjson_obj_get(item, "item");
    if (track == nullptr) track = yyjson_obj_get(item, "track");
    if (str_eq(web_str(yyjson_obj_get(track, "uri")), look->uri) ||
        str_eq(web_str(yyjson_obj_get(yyjson_obj_get(track, "linked_from"), "uri")), look->uri)) {
        look->found = true;
    }
}

STATUS enum status spt_web_playlist_add(struct spt_web *w, str playlist_id, str uri, bool *there, struct error *err) {
    // looked for first, so the playlist holds it once and never loses it
    struct web_look look = {.uri = uri};
    struct buf items;
    buf_init(&items, w->a);
    web_endpoint(&items, "playlists/", playlist_id, "/items");
    enum status looked = spt_web_all_pages(w, buf_str(&items), 0, web_each_look, &look, err);
    buf_drop(&items);
    *there = look.found;
    if (looked != status_ok || look.found) return looked;
    struct buf body;
    buf_init(&body, w->a);
    struct decl_json_writer j;
    decl_json_writer_init(&j, &body, decl_json_compact);
    decl_json_object_begin(&j);
    decl_json_key(&j, STR("uris"));
    decl_json_array_begin(&j);
    decl_json_string(&j, uri);
    decl_json_array_end(&j);
    decl_json_object_end(&j);
    struct buf e;
    buf_init(&e, w->a);
    web_endpoint(&e, "playlists/", playlist_id, "/items");
    str json = buf_str(&body);
    enum status result = web_player(w, STR("POST"), &e, nullptr, &json, err);
    buf_drop(&body);
    return result;
}

STATUS enum status spt_web_playlist_reorder(struct spt_web *w, str playlist_id, size_t insert_index, size_t range_start,
                                            const size_t *range_length, const str *snapshot_id, struct error *err) {
    size_t insert_before = insert_index > range_start ? insert_index + 1 : insert_index;
    struct buf body;
    buf_init(&body, w->a);
    struct decl_json_writer j;
    decl_json_writer_init(&j, &body, decl_json_compact);
    decl_json_object_begin(&j);
    decl_json_key(&j, STR("range_start"));
    decl_json_i64(&j, (int64_t)range_start);
    decl_json_key(&j, STR("insert_before"));
    decl_json_i64(&j, (int64_t)insert_before);
    if (range_length != nullptr) {
        decl_json_key(&j, STR("range_length"));
        decl_json_u64(&j, *range_length);
    }
    if (snapshot_id != nullptr) {
        decl_json_key(&j, STR("snapshot_id"));
        decl_json_string(&j, *snapshot_id);
    }
    decl_json_object_end(&j);
    struct buf e;
    buf_init(&e, w->a);
    web_endpoint(&e, "playlists/", playlist_id, "/items");
    str json = buf_str(&body);
    enum status result = web_player(w, STR("PUT"), &e, nullptr, &json, err);
    buf_drop(&body);
    return result;
}

STATUS enum status spt_web_create_playlist(struct spt_web *w, str name, bool public_, bool collaborative, str desc,
                                           struct spt_playlist *out, struct error *err) {
    *out = (struct spt_playlist){0};
    struct buf body;
    buf_init(&body, w->a);
    struct decl_json_writer j;
    decl_json_writer_init(&j, &body, decl_json_compact);
    decl_json_object_begin(&j);
    decl_json_key(&j, STR("name"));
    decl_json_string(&j, name);
    decl_json_key(&j, STR("public"));
    decl_json_bool(&j, public_);
    decl_json_key(&j, STR("collaborative"));
    decl_json_bool(&j, collaborative);
    decl_json_key(&j, STR("description"));
    decl_json_string(&j, desc);
    decl_json_object_end(&j);
    str json = buf_str(&body);
    struct buf answer;
    buf_init(&answer, w->a);
    enum status result = spt_web_call(w, STR("POST"), STR("me/playlists"), &json, &answer, err);
    buf_drop(&body);
    if (result == status_ok) {
        yyjson_doc *doc = yyjson_read(answer.ptr, answer.len, 0);
        if (doc == nullptr || !spt_playlist_from_api(yyjson_doc_get_root(doc), true, out, w->a)) {
            error_set(err, "json parse error: not a playlist");
            result = status_failed;
        }
        yyjson_doc_free(doc);
    }
    buf_drop(&answer);
    return result;
}

// "me/library<rest>?uris=<uri>", form-encoded.
static struct buf web_library(struct spt_web *w, const char *rest, str uri) {
    struct buf e;
    buf_init(&e, w->a);
    buf_format(&e, "me/library%s?uris=", rest);
    spt_form_encode(&e, uri);
    return e;
}

STATUS enum status spt_web_library_contains(struct spt_web *w, str uri, bool *contains, struct error *err) {
    *contains = false;
    struct buf e = web_library(w, "/contains", uri);
    yyjson_doc *doc = nullptr;
    enum status result = web_get_json(w, buf_str(&e), &doc, err);
    buf_drop(&e);
    if (result != status_ok) return result;
    yyjson_val *first = yyjson_arr_get(yyjson_doc_get_root(doc), 0);
    if (!yyjson_is_bool(first)) {
        error_set(err, "json parse error: not a list of bools");
        result = status_failed;
    } else {
        *contains = yyjson_get_bool(first);
    }
    yyjson_doc_free(doc);
    return result;
}

STATUS enum status spt_web_library_add(struct spt_web *w, str uri, struct error *err) {
    struct buf e = web_library(w, "", uri);
    return web_player(w, STR("PUT"), &e, nullptr, nullptr, err);
}

STATUS enum status spt_web_library_remove(struct spt_web *w, str uri, struct error *err) {
    struct buf e = web_library(w, "", uri);
    return web_player(w, STR("DELETE"), &e, nullptr, nullptr, err);
}
