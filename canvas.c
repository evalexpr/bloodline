// Native side of canvas.blood: one window or headless frame sink, drawn with cairo.
// The canvas is a single process-wide object driven from the thread that runs main.

#define SDL_MAIN_HANDLED
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <SDL2/SDL.h>
#include <cairo/cairo.h>
#include <jpeglib.h>

// Blood compiles C without CPATH, and FreeType's headers need their own include root.
// These are the only FreeType and cairo-ft entry points the canvas uses.
typedef struct FT_LibraryRec_ *FT_Library;
typedef struct FT_FaceRec_ *FT_Face;
typedef int FT_Error;
FT_Error FT_Init_FreeType(FT_Library *library);
FT_Error FT_New_Face(FT_Library library, const char *path, long index, FT_Face *face);
FT_Error FT_Done_Face(FT_Face face);
cairo_font_face_t *cairo_ft_font_face_create_for_ft_face(FT_Face face, int load_flags);

extern char **environ;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum {
    FLAG_FULLSCREEN = 1,
    FLAG_FRAMELESS = 2,
    FLAG_HIGH_DPI = 4,
    FLAG_FIXED_WINDOW = 8,
    FLAG_NO_VSYNC = 16,
    FLAG_MULTI_SAMPLING = 32,
    FLAG_MP4 = 64,
    FLAG_PNG = 128,
};

enum { EV_NONE, EV_QUIT, EV_KEY, EV_MOTION, EV_DOWN, EV_UP, EV_WHEEL, EV_RESIZE };
enum { KEY_F12 = 1001, KEY_ALT_ENTER, KEY_KP_PLUS, KEY_KP_MINUS, KEY_LEFT, KEY_RIGHT };

typedef enum { SINK_WINDOW, SINK_PPM, SINK_MP4, SINK_PNG } sink_kind;

#define MAX_LEVELS 15
#define MAX_TINTS 256
#define IMAGE_BUCKETS 1024
#define GLOW_SIZE 256
#define GLOW_SLOTS 48
#define GLOW_MAX_CACHED 768
#define CULL_MARGIN 4096.0
#define DIRECT_MAX_HALF_WIDTH 4.0
#define DIRECT_MAX_RADIUS 24.0

// One mip level of an image multiplied by a tint. Many users often share one avatar.
typedef struct {
    uint32_t tint;
    int level;
    cairo_surface_t *surface;
} tinted_level;

typedef struct image {
    struct image *next;
    uint64_t hash;
    char *path;
    int ok;
    int width, height;
    cairo_surface_t *level[MAX_LEVELS];
    tinted_level *tints;
    int ntints;
    int evict;
} image;

// The glow falloff pre-scaled to one device-pixel diameter, so drawing is a plain mask blit.
typedef struct {
    int diameter;
    unsigned used;
    cairo_surface_t *mask;
} glow_slot;

static struct {
    int open;
    sink_kind sink;
    int width, height;
    int pw, ph;
    cairo_surface_t *surface;
    cairo_t *cr;
    int transparent;
    int failed;
    int cairo_reported;

    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    int pending_resize;
    float wheel;

    int fd;
    int own_fd;
    pid_t child;
    int fps;
    unsigned char *rgb;
    unsigned char *last;
    int last_transparent;
    int presented;
    int signals;
    struct sigaction old_int, old_term, old_pipe;

    FT_Library ft;
    cairo_font_face_t *font;
    cairo_font_options_t *font_options;
    cairo_surface_t *glow;
    glow_slot glows[GLOW_SLOTS];
    unsigned frame;
    image *images[IMAGE_BUCKETS];

    char *text;
    size_t text_cap;
} C = { .fd = -1, .child = -1 };

static volatile sig_atomic_t quit_signal;

static void diag(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void diag(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fputs("bloodline: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

static char *copy_bytes(const uint8_t *bytes, size_t n) {
    if (n && memchr(bytes, 0, n)) return NULL;
    char *s = malloc(n + 1);
    if (!s) return NULL;
    if (n) memcpy(s, bytes, n);
    s[n] = 0;
    return s;
}

static int finite2(double a, double b) { return isfinite(a) && isfinite(b); }

static void set_colour(cairo_t *cr, uint32_t colour, double alpha) {
    cairo_set_source_rgba(cr, ((colour >> 16) & 0xff) / 255.0, ((colour >> 8) & 0xff) / 255.0,
                          (colour & 0xff) / 255.0, alpha > 1 ? 1 : alpha);
}

static int visible_box(double x0, double y0, double x1, double y1) {
    return x1 >= 0 && y1 >= 0 && x0 <= C.width && y0 <= C.height;
}

// Fonts

static const char *const default_fonts[] = {
    "/opt/homebrew/share/gource/fonts/FreeSans.ttf",
    "/usr/local/share/gource/fonts/FreeSans.ttf",
    "/usr/share/gource/fonts/FreeSans.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
    "/usr/share/fonts/gnu-free/FreeSans.otf",
    "/usr/share/fonts/gnu-free/FreeSans.ttf",
    "/System/Library/Fonts/Helvetica.ttc",
    "/System/Library/Fonts/Supplemental/Arial.ttf",
    "/Library/Fonts/Arial.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
};

static const cairo_user_data_key_t face_key;

static void done_face(void *face) { FT_Done_Face((FT_Face)face); }

static cairo_font_face_t *load_font(const char *path, int report) {
    if (!C.ft && FT_Init_FreeType(&C.ft)) {
        C.ft = NULL;
        if (report) diag("cannot start FreeType");
        return NULL;
    }
    FT_Face face;
    FT_Error error = FT_New_Face(C.ft, path, 0, &face);
    if (error) {
        if (report) diag("cannot load font '%s' (FreeType error %d)", path, error);
        return NULL;
    }
    cairo_font_face_t *font = cairo_ft_font_face_create_for_ft_face(face, 0);
    if (cairo_font_face_status(font) ||
        cairo_font_face_set_user_data(font, &face_key, face, done_face)) {
        if (report) diag("cannot use font '%s': %s", path, cairo_status_to_string(cairo_font_face_status(font)));
        cairo_font_face_destroy(font);
        FT_Done_Face(face);
        return NULL;
    }
    return font;
}

static int open_font(const char *path) {
    if (*path) {
        C.font = load_font(path, 1);
        return C.font != NULL;
    }
    for (size_t i = 0; i < sizeof default_fonts / sizeof *default_fonts && !C.font; i++) {
        if (access(default_fonts[i], R_OK) == 0) C.font = load_font(default_fonts[i], 0);
    }
    if (!C.font) C.font = cairo_toy_font_face_create("sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    if (cairo_font_face_status(C.font)) {
        diag("no usable font: %s", cairo_status_to_string(cairo_font_face_status(C.font)));
        return 0;
    }
    return 1;
}

// Text must be valid UTF-8 for cairo, or the whole context stops drawing.
static const char *clean_text(const uint8_t *s, size_t n, size_t *out_len) {
    size_t need = n * 3 + 1;
    if (need > C.text_cap) {
        char *grown = realloc(C.text, need);
        if (!grown) return NULL;
        C.text = grown;
        C.text_cap = need;
    }
    char *o = C.text;
    size_t i = 0;
    while (i < n) {
        uint8_t b = s[i];
        if (b < 0x80) {
            *o++ = (b < 0x20 || b == 0x7f) ? ' ' : (char)b;
            i++;
            continue;
        }
        size_t len = b >= 0xf0 && b <= 0xf4 ? 4 : b >= 0xe0 ? 3 : b >= 0xc2 && b <= 0xdf ? 2 : 0;
        int ok = len > 0 && b < 0xf5 && i + len <= n;
        for (size_t k = 1; ok && k < len; k++) ok = (s[i + k] & 0xc0) == 0x80;
        if (ok && len == 3) {
            uint8_t c = s[i + 1];
            ok = !(b == 0xe0 && c < 0xa0) && !(b == 0xed && c >= 0xa0);
        }
        if (ok && len == 4) {
            uint8_t c = s[i + 1];
            ok = !(b == 0xf0 && c < 0x90) && !(b == 0xf4 && c >= 0x90);
        }
        if (ok) {
            memcpy(o, s + i, len);
            o += len;
            i += len;
        } else {
            memcpy(o, "\xef\xbf\xbd", 3);
            o += 3;
            i++;
        }
    }
    *o = 0;
    *out_len = (size_t)(o - C.text);
    return C.text;
}

// Surfaces

static void setup_context(cairo_t *cr, int flags_antialias) {
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_antialias(cr, flags_antialias ? CAIRO_ANTIALIAS_BEST : CAIRO_ANTIALIAS_GOOD);
    cairo_set_font_face(cr, C.font);
    cairo_set_font_options(cr, C.font_options);
}

static int antialias_best;

static int make_surface(int pw, int ph, int lw, int lh) {
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(surface)) {
        diag("cannot create a %dx%d frame: %s", pw, ph, cairo_status_to_string(cairo_surface_status(surface)));
        cairo_surface_destroy(surface);
        return 0;
    }
    cairo_surface_set_device_scale(surface, (double)pw / lw, (double)ph / lh);
    cairo_t *cr = cairo_create(surface);
    setup_context(cr, antialias_best);
    if (C.cr) cairo_destroy(C.cr);
    if (C.surface) cairo_surface_destroy(C.surface);
    C.surface = surface;
    C.cr = cr;
    C.pw = pw;
    C.ph = ph;
    C.width = lw;
    C.height = lh;
    return 1;
}

static void make_glow(void) {
    cairo_surface_t *glow = cairo_image_surface_create(CAIRO_FORMAT_A8, GLOW_SIZE, GLOW_SIZE);
    if (cairo_surface_status(glow)) {
        cairo_surface_destroy(glow);
        return;
    }
    cairo_surface_flush(glow);
    unsigned char *data = cairo_image_surface_get_data(glow);
    int stride = cairo_image_surface_get_stride(glow);
    double half = GLOW_SIZE / 2.0;
    for (int y = 0; y < GLOW_SIZE; y++) {
        for (int x = 0; x < GLOW_SIZE; x++) {
            double dx = (x + 0.5 - half) / half, dy = (y + 0.5 - half) / half;
            double t = 1.0 - sqrt(dx * dx + dy * dy);
            data[y * stride + x] = t > 0 ? (unsigned char)lrint(255.0 * t * t) : 0;
        }
    }
    cairo_surface_mark_dirty(glow);
    C.glow = glow;
}

// Images

static uint64_t hash_path(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return h;
}

static cairo_surface_t *argb(cairo_surface_t *s) {
    if (cairo_image_surface_get_format(s) == CAIRO_FORMAT_ARGB32) return s;
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, cairo_image_surface_get_width(s),
                                                      cairo_image_surface_get_height(s));
    cairo_t *cr = cairo_create(out);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return out;
}

struct jpeg_fail {
    struct jpeg_error_mgr mgr;
    jmp_buf jump;
    char message[JMSG_LENGTH_MAX];
};

static void jpeg_fail_exit(j_common_ptr info) {
    struct jpeg_fail *fail = (struct jpeg_fail *)info->err;
    info->err->format_message(info, fail->message);
    longjmp(fail->jump, 1);
}

static void jpeg_quiet(j_common_ptr info) { (void)info; }

static cairo_surface_t *load_jpeg(const char *path, char *why, size_t why_len) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        snprintf(why, why_len, "%s", strerror(errno));
        return NULL;
    }
    struct jpeg_decompress_struct info;
    struct jpeg_fail fail;
    cairo_surface_t *volatile surface = NULL;
    unsigned char *volatile row = NULL;
    info.err = jpeg_std_error(&fail.mgr);
    fail.mgr.error_exit = jpeg_fail_exit;
    fail.mgr.output_message = jpeg_quiet;
    if (setjmp(fail.jump)) {
        snprintf(why, why_len, "%s", fail.message);
        jpeg_destroy_decompress(&info);
        fclose(file);
        free(row);
        if (surface) cairo_surface_destroy(surface);
        return NULL;
    }
    jpeg_create_decompress(&info);
    jpeg_stdio_src(&info, file);
    jpeg_read_header(&info, TRUE);
    int cmyk = info.jpeg_color_space == JCS_CMYK || info.jpeg_color_space == JCS_YCCK;
    info.out_color_space = cmyk ? JCS_CMYK : JCS_RGB;
    jpeg_start_decompress(&info);
    int w = (int)info.output_width, h = (int)info.output_height, comps = info.output_components;
    surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    row = malloc((size_t)w * (size_t)comps);
    if (cairo_surface_status(surface) || !row) {
        snprintf(why, why_len, "image too large (%dx%d)", w, h);
        jpeg_destroy_decompress(&info);
        fclose(file);
        free(row);
        cairo_surface_destroy(surface);
        return NULL;
    }
    cairo_surface_flush(surface);
    unsigned char *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    while (info.output_scanline < info.output_height) {
        JSAMPROW r = row;
        int y = (int)info.output_scanline;
        jpeg_read_scanlines(&info, &r, 1);
        uint32_t *dst = (uint32_t *)(data + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            const unsigned char *p = row + (size_t)x * (size_t)comps;
            uint32_t red, green, blue;
            if (cmyk) {
                red = (uint32_t)p[0] * p[3] / 255;
                green = (uint32_t)p[1] * p[3] / 255;
                blue = (uint32_t)p[2] * p[3] / 255;
            } else {
                red = p[0];
                green = p[1];
                blue = p[2];
            }
            dst[x] = 0xff000000u | red << 16 | green << 8 | blue;
        }
    }
    cairo_surface_mark_dirty(surface);
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    fclose(file);
    free(row);
    return surface;
}

static cairo_surface_t *load_image(const char *path, char *why, size_t why_len) {
    unsigned char magic[8] = {0};
    FILE *file = fopen(path, "rb");
    if (!file) {
        snprintf(why, why_len, "%s", strerror(errno));
        return NULL;
    }
    size_t got = fread(magic, 1, sizeof magic, file);
    fclose(file);
    if (got >= 3 && magic[0] == 0xff && magic[1] == 0xd8 && magic[2] == 0xff) return load_jpeg(path, why, why_len);
    if (got == 8 && memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0) {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (cairo_surface_status(s)) {
            snprintf(why, why_len, "%s", cairo_status_to_string(cairo_surface_status(s)));
            cairo_surface_destroy(s);
            return NULL;
        }
        return argb(s);
    }
    snprintf(why, why_len, "not a PNG or JPEG file");
    return NULL;
}

static image *find_image(const char *path) {
    uint64_t hash = hash_path(path);
    image **slot = &C.images[hash & (IMAGE_BUCKETS - 1)];
    for (image *it = *slot; it; it = it->next) {
        if (it->hash == hash && strcmp(it->path, path) == 0) return it;
    }
    image *it = calloc(1, sizeof *it);
    char *copy = strdup(path);
    if (!it || !copy) {
        free(it);
        free(copy);
        return NULL;
    }
    it->path = copy;
    it->hash = hash;
    char why[256] = "";
    cairo_surface_t *s = load_image(path, why, sizeof why);
    if (s) {
        it->ok = 1;
        it->width = cairo_image_surface_get_width(s);
        it->height = cairo_image_surface_get_height(s);
        it->level[0] = s;
    } else {
        diag("cannot load image '%s': %s", path, why);
    }
    it->next = *slot;
    *slot = it;
    return it;
}

static cairo_surface_t *halve(cairo_surface_t *s) {
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, nw, nh);
    if (cairo_surface_status(out)) {
        cairo_surface_destroy(out);
        return NULL;
    }
    cairo_t *cr = cairo_create(out);
    cairo_scale(cr, (double)nw / w, (double)nh / h);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    return out;
}

// Smallest mip level still at least as large as the target pixel size.
static int level_for(image *it, double tw, double th) {
    int i = 0;
    for (;;) {
        cairo_surface_t *s = it->level[i];
        int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
        if (i + 1 >= MAX_LEVELS || w < 2 || h < 2 || w / 2 < tw || h / 2 < th) return i;
        if (!it->level[i + 1] && !(it->level[i + 1] = halve(s))) return i;
        i++;
    }
}

static cairo_surface_t *multiply(cairo_surface_t *base, uint32_t tint) {
    int w = cairo_image_surface_get_width(base), h = cairo_image_surface_get_height(base);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(s)) {
        cairo_surface_destroy(s);
        return NULL;
    }
    cairo_surface_flush(base);
    cairo_surface_flush(s);
    const unsigned char *src = cairo_image_surface_get_data(base);
    unsigned char *dst = cairo_image_surface_get_data(s);
    int src_stride = cairo_image_surface_get_stride(base), dst_stride = cairo_image_surface_get_stride(s);
    uint32_t tr = (tint >> 16) & 0xff, tg = (tint >> 8) & 0xff, tb = tint & 0xff;
    for (int y = 0; y < h; y++) {
        const uint32_t *a = (const uint32_t *)(src + (size_t)y * (size_t)src_stride);
        uint32_t *b = (uint32_t *)(dst + (size_t)y * (size_t)dst_stride);
        for (int x = 0; x < w; x++) {
            uint32_t p = a[x];
            uint32_t r = ((p >> 16) & 0xff) * tr / 255, g = ((p >> 8) & 0xff) * tg / 255, bl = (p & 0xff) * tb / 255;
            b[x] = (p & 0xff000000u) | r << 16 | g << 8 | bl;
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

static cairo_surface_t *tinted(image *it, int level, uint32_t tint) {
    cairo_surface_t *base = it->level[level];
    if (tint == 0xffffff) return base;
    for (int i = 0; i < it->ntints; i++) {
        if (it->tints[i].tint == tint && it->tints[i].level == level) return it->tints[i].surface;
    }
    if (!it->tints && !(it->tints = calloc(MAX_TINTS, sizeof *it->tints))) return base;
    cairo_surface_t *s = multiply(base, tint);
    if (!s) return base;
    tinted_level *slot;
    if (it->ntints < MAX_TINTS) {
        slot = &it->tints[it->ntints++];
    } else {
        slot = &it->tints[it->evict];
        it->evict = (it->evict + 1) % MAX_TINTS;
        cairo_surface_destroy(slot->surface);
    }
    *slot = (tinted_level){tint, level, s};
    return s;
}

static void free_images(void) {
    for (int b = 0; b < IMAGE_BUCKETS; b++) {
        image *it = C.images[b];
        while (it) {
            image *next = it->next;
            for (int i = 0; i < MAX_LEVELS; i++) {
                if (it->level[i]) cairo_surface_destroy(it->level[i]);
            }
            for (int i = 0; i < it->ntints; i++) cairo_surface_destroy(it->tints[i].surface);
            free(it->tints);
            free(it->path);
            free(it);
            it = next;
        }
        C.images[b] = NULL;
    }
}

// Headless sinks

static int write_all(int fd, const void *bytes, size_t n) {
    const unsigned char *p = bytes;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        p += w;
        n -= (size_t)w;
    }
    return 1;
}

static void on_quit_signal(int sig) {
    (void)sig;
    quit_signal = 1;
}

static void catch_signals(void) {
    struct sigaction quit = {0}, ignore = {0};
    quit.sa_handler = on_quit_signal;
    quit.sa_flags = SA_RESTART | SA_RESETHAND;
    sigemptyset(&quit.sa_mask);
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    quit_signal = 0;
    sigaction(SIGINT, &quit, &C.old_int);
    sigaction(SIGTERM, &quit, &C.old_term);
    sigaction(SIGPIPE, &ignore, &C.old_pipe);
    C.signals = 1;
}

static void restore_signals(void) {
    if (!C.signals) return;
    sigaction(SIGINT, &C.old_int, NULL);
    sigaction(SIGTERM, &C.old_term, NULL);
    sigaction(SIGPIPE, &C.old_pipe, NULL);
    C.signals = 0;
}

static int reap(void) {
    if (C.child < 0) return 1;
    int status = 0;
    pid_t got;
    do got = waitpid(C.child, &status, 0);
    while (got < 0 && errno == EINTR);
    C.child = -1;
    if (got < 0) {
        diag("cannot wait for ffmpeg: %s", strerror(errno));
        return 0;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 1;
    if (WIFEXITED(status)) diag("ffmpeg failed with exit status %d", WEXITSTATUS(status));
    else diag("ffmpeg was killed by signal %d", WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return 0;
}

static int spawn_ffmpeg(const char *output) {
    char size[32], rate[16];
    snprintf(size, sizeof size, "%dx%d", C.width, C.height);
    snprintf(rate, sizeof rate, "%d", C.fps);
    int to_stdout = strcmp(output, "-") == 0;
    const char *argv[40];
    int n = 0;
    const char *head[] = {"ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24",
                          "-video_size", size, "-framerate", rate, "-i", "pipe:0", "-vf",
                          "pad=ceil(iw/2)*2:ceil(ih/2)*2", "-c:v", "libx264", "-preset", "medium", "-crf", "18",
                          "-pix_fmt", "yuv420p"};
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) argv[n++] = head[i];
    if (to_stdout) {
        argv[n++] = "-movflags";
        argv[n++] = "frag_keyframe+empty_moov";
        argv[n++] = "-f";
        argv[n++] = "mp4";
        argv[n++] = "pipe:1";
    } else {
        argv[n++] = "-movflags";
        argv[n++] = "+faststart";
        argv[n++] = "-f";
        argv[n++] = "mp4";
        argv[n++] = output;
    }
    argv[n] = NULL;

    int fds[2];
    if (pipe(fds) != 0) {
        diag("cannot create a pipe to ffmpeg: %s", strerror(errno));
        return 0;
    }
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    short spawn_flags = POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETPGROUP;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[0], STDIN_FILENO);
    if (fds[0] != STDIN_FILENO) posix_spawn_file_actions_addclose(&actions, fds[0]);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    // ffmpeg inherits only the frame pipe, stdout and stderr.
    posix_spawn_file_actions_addinherit_np(&actions, STDOUT_FILENO);
    posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
    spawn_flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_init(&attr);
    sigset_t defaults, none;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    sigemptyset(&none);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setsigmask(&attr, &none);
    // Own process group, so a terminal Ctrl-C reaches only us and we finish the file cleanly.
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, spawn_flags);
    pid_t pid;
    int error = posix_spawnp(&pid, "ffmpeg", &actions, &attr, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close(fds[0]);
    if (error) {
        close(fds[1]);
        diag("cannot run ffmpeg: %s", strerror(error));
        return 0;
    }
    C.child = pid;
    C.fd = fds[1];
    C.own_fd = 1;
    return 1;
}

static int open_file_sink(const char *output) {
    if (strcmp(output, "-") == 0) {
        if (isatty(STDOUT_FILENO)) {
            diag("refusing to write image data to a terminal; redirect stdout or name a file");
            return 0;
        }
        C.fd = STDOUT_FILENO;
        C.own_fd = 0;
        return 1;
    }
    C.fd = open(output, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (C.fd < 0) {
        diag("cannot write '%s': %s", output, strerror(errno));
        return 0;
    }
    C.own_fd = 1;
    return 1;
}

// Premultiplied ARGB over black is exactly its RGB channels.
static void pack_rgb(const unsigned char *src, int stride, unsigned char *out) {
    for (int y = 0; y < C.ph; y++) {
        const uint32_t *row = (const uint32_t *)(src + (size_t)y * (size_t)stride);
        for (int x = 0; x < C.pw; x++) {
            uint32_t p = row[x];
            *out++ = (unsigned char)(p >> 16);
            *out++ = (unsigned char)(p >> 8);
            *out++ = (unsigned char)p;
        }
    }
}

static cairo_status_t png_to_fd(void *closure, const unsigned char *data, unsigned int length) {
    return write_all(*(int *)closure, data, length) ? CAIRO_STATUS_SUCCESS : CAIRO_STATUS_WRITE_ERROR;
}

// Writes ARGB pixels as RGBA PNG when transparent, else RGB.
static int write_png(int fd, unsigned char *pixels, int stride, int transparent) {
    cairo_surface_t *s = cairo_image_surface_create_for_data(
        pixels, transparent ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, C.pw, C.ph, stride);
    cairo_status_t status = cairo_surface_status(s);
    if (!status) status = cairo_surface_write_to_png_stream(s, png_to_fd, &fd);
    cairo_surface_destroy(s);
    if (status) diag("cannot write PNG: %s", status == CAIRO_STATUS_WRITE_ERROR ? strerror(errno) : cairo_status_to_string(status));
    return status == CAIRO_STATUS_SUCCESS;
}

// Window

static int parse_position(const char *s, int *x, int *y) {
    char *end;
    errno = 0;
    long a = strtol(s, &end, 10);
    if (end == s || (*end != 'x' && *end != 'X') || errno) return 0;
    const char *t = end + 1;
    long b = strtol(t, &end, 10);
    if (end == t || *end || errno || a < -100000 || a > 100000 || b < -100000 || b > 100000) return 0;
    *x = (int)a;
    *y = (int)b;
    return 1;
}

static int make_texture(void) {
    if (C.texture) SDL_DestroyTexture(C.texture);
    C.texture = SDL_CreateTexture(C.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, C.pw, C.ph);
    if (!C.texture) {
        diag("cannot create a %dx%d texture: %s", C.pw, C.ph, SDL_GetError());
        return 0;
    }
    SDL_SetTextureBlendMode(C.texture, SDL_BLENDMODE_NONE);
    return 1;
}

// Rebuilds the frame when the window's point or pixel size changed. Returns 0 on failure and
// sets *resized when the point size, the one callers draw in, changed.
static int sync_window_size(int *resized) {
    int lw, lh, pw, ph;
    SDL_GetWindowSize(C.window, &lw, &lh);
    if (SDL_GetRendererOutputSize(C.renderer, &pw, &ph) != 0) {
        pw = lw;
        ph = lh;
    }
    if (lw < 1) lw = 1;
    if (lh < 1) lh = 1;
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    *resized = lw != C.width || lh != C.height;
    if (!*resized && pw == C.pw && ph == C.ph && C.texture) return 1;
    if (make_surface(pw, ph, lw, lh) && make_texture()) return 1;
    C.failed = 1;
    return 0;
}

static int open_window(int width, int height, int flags, int screen, const char *position, const char *title) {
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        diag("cannot start the display: %s", SDL_GetError());
        return 0;
    }
    int displays = SDL_GetNumVideoDisplays();
    int display = 0;
    if (screen > 0) {
        if (screen <= displays) display = screen - 1;
        else diag("screen %d not found (%d available); using screen 1", screen, displays);
    }
    int x = (int)SDL_WINDOWPOS_CENTERED_DISPLAY(display), y = (int)SDL_WINDOWPOS_CENTERED_DISPLAY(display);
    if (*position && !parse_position(position, &x, &y)) {
        diag("invalid window position '%s' (expected XxY)", position);
        return 0;
    }
    if (width <= 0 || height <= 0) {
        SDL_DisplayMode mode;
        if (flags & FLAG_FULLSCREEN && SDL_GetDesktopDisplayMode(display, &mode) == 0) {
            width = mode.w;
            height = mode.h;
        } else {
            width = 1024;
            height = 768;
        }
    }
    Uint32 window_flags = SDL_WINDOW_SHOWN;
    if (flags & FLAG_HIGH_DPI) window_flags |= SDL_WINDOW_ALLOW_HIGHDPI;
    if (flags & FLAG_FRAMELESS) window_flags |= SDL_WINDOW_BORDERLESS;
    if (!(flags & FLAG_FIXED_WINDOW)) window_flags |= SDL_WINDOW_RESIZABLE;
    if (flags & FLAG_FULLSCREEN) window_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    C.window = SDL_CreateWindow(*title ? title : "Bloodline", x, y, width, height, window_flags);
    if (!C.window) {
        diag("cannot open a %dx%d window: %s", width, height, SDL_GetError());
        return 0;
    }
    Uint32 vsync = flags & FLAG_NO_VSYNC ? 0 : SDL_RENDERER_PRESENTVSYNC;
    C.renderer = SDL_CreateRenderer(C.window, -1, SDL_RENDERER_ACCELERATED | vsync);
    if (!C.renderer) C.renderer = SDL_CreateRenderer(C.window, -1, SDL_RENDERER_SOFTWARE);
    if (!C.renderer) {
        diag("cannot create a renderer: %s", SDL_GetError());
        return 0;
    }
    SDL_StopTextInput();
    int resized;
    if (!sync_window_size(&resized)) return 0;
    C.pending_resize = C.width != width || C.height != height;
    return 1;
}

static void close_window(void) {
    if (C.texture) SDL_DestroyTexture(C.texture);
    if (C.renderer) SDL_DestroyRenderer(C.renderer);
    if (C.window) SDL_DestroyWindow(C.window);
    C.texture = NULL;
    C.renderer = NULL;
    C.window = NULL;
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_Quit();
}

static int32_t key_code(const SDL_KeyboardEvent *e) {
    SDL_Keycode k = e->keysym.sym;
    if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && (e->keysym.mod & KMOD_ALT)) return KEY_ALT_ENTER;
    switch (k) {
    case SDLK_F12: return KEY_F12;
    case SDLK_KP_PLUS: return KEY_KP_PLUS;
    case SDLK_KP_MINUS: return KEY_KP_MINUS;
    case SDLK_LEFT: return KEY_LEFT;
    case SDLK_RIGHT: return KEY_RIGHT;
    case SDLK_KP_ENTER: return '\r';
    default: break;
    }
    if (k > 0 && k < 128) return (k >= 'A' && k <= 'Z') ? k + 32 : k;
    return 0;
}

static int32_t mouse_button(Uint8 b) {
    return b == SDL_BUTTON_LEFT ? 1 : b == SDL_BUTTON_MIDDLE ? 2 : b == SDL_BUTTON_RIGHT ? 3 : 0;
}

static void put(int32_t *data, size_t n, size_t i, int32_t v) {
    if (i < n) data[i] = v;
}

// Public API

int32_t bl_close(void);

int32_t bl_open(int32_t width, int32_t height, int32_t flags, int32_t screen, const uint8_t *position,
                size_t position_len, const uint8_t *title, size_t title_len, const uint8_t *font, size_t font_len,
                const uint8_t *output, size_t output_len, int32_t fps) {
    if (C.open) {
        diag("canvas is already open");
        return 0;
    }
    char *pos = copy_bytes(position, position_len), *name = copy_bytes(title, title_len);
    char *font_path = copy_bytes(font, font_len), *out = copy_bytes(output, output_len);
    int ok = 0;
    if (!pos || !name || !font_path || !out) {
        diag("open arguments must not contain NUL bytes");
        goto done;
    }
    int headless = *out != 0;
    if ((flags & FLAG_MP4) && (flags & FLAG_PNG)) {
        diag("choose either MP4 or PNG output, not both");
        goto done;
    }
    if (!headless && (flags & (FLAG_MP4 | FLAG_PNG))) {
        diag("MP4 and PNG output need an output path");
        goto done;
    }
    if (headless && (width <= 0 || height <= 0 || width > 16384 || height > 16384)) {
        diag("invalid output size %dx%d", width, height);
        goto done;
    }
    if (!C.font_options) {
        C.font_options = cairo_font_options_create();
        cairo_font_options_set_antialias(C.font_options, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(C.font_options, CAIRO_HINT_STYLE_SLIGHT);
        cairo_font_options_set_hint_metrics(C.font_options, CAIRO_HINT_METRICS_OFF);
    }
    if (!C.font && !open_font(font_path)) goto done;
    if (!C.glow) make_glow();
    antialias_best = (flags & FLAG_MULTI_SAMPLING) != 0;
    C.failed = 0;
    C.presented = 0;
    C.transparent = 0;
    C.fps = fps > 0 ? fps : 60;
    quit_signal = 0;
    if (!headless) {
        C.sink = SINK_WINDOW;
        if (!open_window(width, height, flags, screen, pos, name)) goto fail;
        ok = 1;
        goto done;
    }
    C.sink = flags & FLAG_MP4 ? SINK_MP4 : flags & FLAG_PNG ? SINK_PNG : SINK_PPM;
    if (!make_surface(width, height, width, height)) goto done;
    catch_signals();
    if (C.sink == SINK_MP4) {
        if (strcmp(out, "-") == 0 && isatty(STDOUT_FILENO)) {
            diag("refusing to write video to a terminal; redirect stdout or name a file");
            goto fail;
        }
        if (!spawn_ffmpeg(out)) goto fail;
    } else if (!open_file_sink(out)) {
        goto fail;
    }
    if (C.sink != SINK_PNG) C.rgb = malloc((size_t)C.pw * (size_t)C.ph * 3 + 64);
    else C.last = malloc((size_t)cairo_image_surface_get_stride(C.surface) * (size_t)C.ph);
    if (!C.rgb && !C.last) {
        diag("out of memory for a %dx%d frame", width, height);
        goto fail;
    }
    ok = 1;
    goto done;
fail:
    C.open = 1;
    bl_close();
done:
    C.open = ok;
    free(pos);
    free(name);
    free(font_path);
    free(out);
    return ok;
}

int32_t bl_poll(int32_t *data, size_t n) {
    if (!C.open) return EV_NONE;
    if (C.sink != SINK_WINDOW) return quit_signal ? EV_QUIT : EV_NONE;
    if (C.pending_resize) {
        C.pending_resize = 0;
        put(data, n, 0, C.width);
        put(data, n, 1, C.height);
        return EV_RESIZE;
    }
    SDL_Event e;
    // SDL_PollEvent stops at the sentinel its pump leaves; events pushed after the pump are
    // already queued, so take them too instead of a frame late.
    while (SDL_PollEvent(&e) || SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) > 0) {
        switch (e.type) {
        case SDL_QUIT:
            return EV_QUIT;
        case SDL_KEYDOWN: {
            int32_t key = key_code(&e.key);
            if (!key) break;
            put(data, n, 0, key);
            return EV_KEY;
        }
        case SDL_MOUSEMOTION: {
            Uint32 s = e.motion.state;
            int32_t held = s & SDL_BUTTON_LMASK ? 1 : s & SDL_BUTTON_MMASK ? 2 : s & SDL_BUTTON_RMASK ? 3 : 0;
            put(data, n, 0, e.motion.x);
            put(data, n, 1, e.motion.y);
            put(data, n, 2, held);
            put(data, n, 3, e.motion.xrel);
            put(data, n, 4, e.motion.yrel);
            return EV_MOTION;
        }
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            int32_t button = mouse_button(e.button.button);
            if (!button) break;
            put(data, n, 0, e.button.x);
            put(data, n, 1, e.button.y);
            put(data, n, 2, button);
            return e.type == SDL_MOUSEBUTTONDOWN ? EV_DOWN : EV_UP;
        }
        case SDL_MOUSEWHEEL: {
            // Whole ticks from the precise delta, so trackpads zoom smoothly; sdl2-compat leaves
            // the integer field empty for some events. Like Gource, natural scrolling is respected.
            C.wheel += e.wheel.preciseY;
            int32_t ticks = (int32_t)C.wheel;
            C.wheel -= (float)ticks;
            if (!ticks) break;
            put(data, n, 0, ticks);
            return EV_WHEEL;
        }
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                int resized;
                if (sync_window_size(&resized) && resized) {
                    put(data, n, 0, C.width);
                    put(data, n, 1, C.height);
                    return EV_RESIZE;
                }
            }
            break;
        case SDL_RENDER_TARGETS_RESET:
        case SDL_RENDER_DEVICE_RESET:
            if (!make_texture()) C.failed = 1;
            break;
        default:
            break;
        }
    }
    return EV_NONE;
}

double bl_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

void bl_cursor(int32_t visible) {
    if (C.open && C.sink == SINK_WINDOW) SDL_ShowCursor(visible ? SDL_ENABLE : SDL_DISABLE);
}

void bl_fullscreen(void) {
    if (!C.open || C.sink != SINK_WINDOW) return;
    Uint32 full = SDL_GetWindowFlags(C.window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (SDL_SetWindowFullscreen(C.window, full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP) != 0)
        diag("cannot toggle fullscreen: %s", SDL_GetError());
}

void bl_begin(uint32_t colour, double alpha) {
    if (!C.cr) return;
    if (cairo_status(C.cr)) {
        if (!C.cairo_reported) diag("drawing failed (%s); recovering", cairo_status_to_string(cairo_status(C.cr)));
        C.cairo_reported = 1;
        cairo_destroy(C.cr);
        C.cr = cairo_create(C.surface);
        setup_context(C.cr, antialias_best);
    }
    if (!isfinite(alpha)) alpha = 1;
    alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
    cairo_reset_clip(C.cr);
    cairo_identity_matrix(C.cr);
    cairo_set_operator(C.cr, CAIRO_OPERATOR_SOURCE);
    set_colour(C.cr, colour, alpha);
    cairo_paint(C.cr);
    cairo_set_operator(C.cr, CAIRO_OPERATOR_OVER);
    C.transparent = alpha < 1;
}

// Clips a segment to a generous box so far-away endpoints cannot overflow cairo's fixed point.
static int clip_segment(double *x0, double *y0, double *x1, double *y1, double pad) {
    double lo_x = -pad, lo_y = -pad, hi_x = C.width + pad, hi_y = C.height + pad;
    double dx = *x1 - *x0, dy = *y1 - *y0, t0 = 0, t1 = 1;
    double p[4] = {-dx, dx, -dy, dy}, q[4] = {*x0 - lo_x, hi_x - *x0, *y0 - lo_y, hi_y - *y0};
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) {
            if (q[i] < 0) return 0;
            continue;
        }
        double r = q[i] / p[i];
        if (p[i] < 0) {
            if (r > t1) return 0;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return 0;
            if (r < t1) t1 = r;
        }
    }
    double ax = *x0, ay = *y0;
    *x0 = ax + t0 * dx;
    *y0 = ay + t0 * dy;
    *x1 = ax + t1 * dx;
    *y1 = ay + t1 * dy;
    return 1;
}

// Thin lines and small discs are drawn straight into the pixels.
typedef struct {
    uint32_t *px;
    int stride, w, h;
    uint32_t r, g, b;
    double alpha;
} pen;

static int pen_for(pen *p, uint32_t colour, double alpha) {
    cairo_surface_flush(C.surface);
    p->px = (uint32_t *)cairo_image_surface_get_data(C.surface);
    p->stride = cairo_image_surface_get_stride(C.surface) / 4;
    p->w = C.pw;
    p->h = C.ph;
    p->r = (colour >> 16) & 0xff;
    p->g = (colour >> 8) & 0xff;
    p->b = colour & 0xff;
    p->alpha = 255.0 * (alpha > 1 ? 1 : alpha);
    return p->px != NULL;
}

static inline uint32_t div255(uint32_t x) {
    x += 128;
    return (x + (x >> 8)) >> 8;
}

// Premultiplied OVER, matching cairo's 8-bit result.
static inline void plot(const pen *p, int x, int y, double coverage) {
    uint32_t sa = (uint32_t)(coverage * p->alpha + 0.5);
    if (!sa) return;
    uint32_t *d = &p->px[(size_t)y * (size_t)p->stride + (size_t)x];
    uint32_t v = *d, keep = 255 - sa;
    uint32_t a = sa + div255((v >> 24) * keep);
    uint32_t r = div255(p->r * sa) + div255(((v >> 16) & 0xff) * keep);
    uint32_t g = div255(p->g * sa) + div255(((v >> 8) & 0xff) * keep);
    uint32_t b = div255(p->b * sa) + div255((v & 0xff) * keep);
    *d = a << 24 | r << 16 | g << 8 | b;
}

// Sample a 4x4 grid only on boundary pixels. A disc is a zero-length segment.
static double coverage16(double x, double y, double dx, double dy, double len2, double radius) {
    int hits = 0;
    for (int i = -3; i <= 3; i += 2) {
        for (int j = -3; j <= 3; j += 2) {
            double px = x + i * 0.125, py = y + j * 0.125;
            double t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
            t = fmax(0, fmin(1, t));
            px -= t * dx;
            py -= t * dy;
            hits += px * px + py * py <= radius * radius;
        }
    }
    return hits / 16.0;
}

// A capsule: walks the major axis and shades the band around the segment by its distance.
static void direct_line(pen *p, double x0, double y0, double x1, double y1, double half) {
    if (!antialias_best && half < 0.5) {
        p->alpha *= half * 2;
        half = 0.5;
    }
    double edge = antialias_best ? 0.54 : 0.5;
    double dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, reach = half + edge;
    int steep = fabs(dy) > fabs(dx);
    double a0 = steep ? y0 : x0, a1 = steep ? y1 : x1, b0 = steep ? x0 : y0, b1 = steep ? x1 : y1;
    if (a0 > a1) {
        double t = a0;
        a0 = a1;
        a1 = t;
        t = b0;
        b0 = b1;
        b1 = t;
    }
    double da = a1 - a0, db = b1 - b0, slope = da > 0 ? db / da : 0;
    double spread = reach * sqrt(1 + slope * slope);
    double outside = reach * reach, inside = half > edge ? (half - edge) * (half - edge) : -1;
    int amax = steep ? p->h : p->w, bmax = steep ? p->w : p->h;
    int ia0 = (int)fmax(0, floor(a0 - reach)), ia1 = (int)fmin(amax - 1, ceil(a1 + reach));
    for (int ia = ia0; ia <= ia1; ia++) {
        double ac = ia + 0.5, t = da > 0 ? (ac - a0) / da : 0;
        double bc = b0 + (t < 0 ? 0 : t > 1 ? 1 : t) * db;
        int ib0 = (int)fmax(0, ceil(bc - spread - 0.5)), ib1 = (int)fmin(bmax - 1, floor(bc + spread - 0.5));
        for (int ib = ib0; ib <= ib1; ib++) {
            double px = steep ? ib + 0.5 : ac, py = steep ? ac : ib + 0.5;
            double u = len2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0;
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            double ex = px - (x0 + u * dx), ey = py - (y0 + u * dy), d2 = ex * ex + ey * ey;
            if (d2 >= outside) continue;
            double coverage = d2 <= inside ? 1 : antialias_best
                ? coverage16(px - x0, py - y0, dx, dy, len2, half)
                : fmin(1, reach - sqrt(d2));
            plot(p, steep ? ib : ia, steep ? ia : ib, coverage);
        }
    }
}

static void direct_dot(pen *p, double cx, double cy, double r) {
    if (!antialias_best && r < 0.5) {
        p->alpha *= r * r * 4;
        r = 0.5;
    }
    double edge = antialias_best ? 0.54 : 0.5;
    double reach = r + edge, inside = r > edge ? (r - edge) * (r - edge) : -1;
    int y0 = (int)fmax(0, floor(cy - reach)), y1 = (int)fmin(p->h - 1, ceil(cy + reach));
    for (int y = y0; y <= y1; y++) {
        double fy = y + 0.5 - cy, span2 = reach * reach - fy * fy;
        if (span2 <= 0) continue;
        double span = sqrt(span2);
        int x0 = (int)fmax(0, ceil(cx - span - 0.5)), x1 = (int)fmin(p->w - 1, floor(cx + span - 0.5));
        for (int x = x0; x <= x1; x++) {
            double fx = x + 0.5 - cx, d2 = fx * fx + fy * fy;
            double coverage = d2 <= inside ? 1 : antialias_best
                ? coverage16(fx, fy, 0, 0, 0, r)
                : fmax(0, fmin(1, reach - sqrt(d2)));
            plot(p, x, y, coverage);
        }
    }
}

void bl_line(double x, double y, double x2, double y2, double width, uint32_t colour, double alpha) {
    if (!C.cr || !(alpha > 0) || !(width > 0) || !finite2(x, y) || !finite2(x2, y2) || width > CULL_MARGIN) return;
    if (!clip_segment(&x, &y, &x2, &y2, width + 2)) return;
    double sx = (double)C.pw / C.width, sy = (double)C.ph / C.height;
    pen p;
    if (width * sx / 2 <= DIRECT_MAX_HALF_WIDTH && pen_for(&p, colour, alpha)) {
        direct_line(&p, x * sx, y * sy, x2 * sx, y2 * sy, width * sx / 2);
        cairo_surface_mark_dirty(C.surface);
        return;
    }
    cairo_new_path(C.cr);
    cairo_move_to(C.cr, x, y);
    cairo_line_to(C.cr, x2, y2);
    cairo_set_line_width(C.cr, width);
    set_colour(C.cr, colour, alpha);
    cairo_stroke(C.cr);
}

void bl_dot(double x, double y, double radius, uint32_t colour, double alpha) {
    if (!C.cr || !(alpha > 0) || !(radius > 0) || !finite2(x, y) || radius > CULL_MARGIN * 4) return;
    if (!visible_box(x - radius, y - radius, x + radius, y + radius)) return;
    double sx = (double)C.pw / C.width, sy = (double)C.ph / C.height;
    pen p;
    if (radius * sx <= DIRECT_MAX_RADIUS && pen_for(&p, colour, alpha)) {
        direct_dot(&p, x * sx, y * sy, radius * sx);
        cairo_surface_mark_dirty(C.surface);
        return;
    }
    cairo_new_path(C.cr);
    cairo_arc(C.cr, x, y, radius, 0, 2 * M_PI);
    set_colour(C.cr, colour, alpha);
    cairo_fill(C.cr);
}

static cairo_surface_t *glow_mask(int diameter) {
    glow_slot *slot = NULL;
    for (int i = 0; i < GLOW_SLOTS; i++) {
        glow_slot *g = &C.glows[i];
        if (g->mask && g->diameter == diameter) {
            g->used = C.frame;
            return g->mask;
        }
        if (!slot || !g->mask || (slot->mask && g->used < slot->used)) slot = g;
    }
    cairo_surface_t *mask = cairo_image_surface_create(CAIRO_FORMAT_A8, diameter, diameter);
    if (cairo_surface_status(mask)) {
        cairo_surface_destroy(mask);
        return NULL;
    }
    cairo_t *cr = cairo_create(mask);
    cairo_scale(cr, (double)diameter / GLOW_SIZE, (double)diameter / GLOW_SIZE);
    cairo_set_source_surface(cr, C.glow, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    if (slot->mask) cairo_surface_destroy(slot->mask);
    *slot = (glow_slot){diameter, C.frame, mask};
    return mask;
}

static void free_glows(void) {
    for (int i = 0; i < GLOW_SLOTS; i++) {
        if (C.glows[i].mask) cairo_surface_destroy(C.glows[i].mask);
        C.glows[i] = (glow_slot){0};
    }
}

void bl_glow(double x, double y, double radius, uint32_t colour, double alpha) {
    if (!C.cr || !C.glow || !(alpha > 0) || !(radius > 0) || !finite2(x, y) || radius > CULL_MARGIN * 4) return;
    if (!visible_box(x - radius, y - radius, x + radius, y + radius)) return;
    cairo_t *cr = C.cr;
    double sx = (double)C.pw / C.width, sy = (double)C.ph / C.height;
    // Soft enough that snapping to whole pixels and 4px diameter steps cannot be seen.
    int diameter = (int)lround(2 * radius * sx);
    if (diameter > 64) diameter = (diameter + 2) / 4 * 4;
    cairo_surface_t *mask = diameter >= 16 && diameter <= GLOW_MAX_CACHED ? glow_mask(diameter) : NULL;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
    set_colour(cr, colour, alpha);
    if (mask) {
        double left = floor(x * sx - diameter / 2.0 + 0.5), top = floor(y * sy - diameter / 2.0 + 0.5);
        cairo_identity_matrix(cr);
        cairo_scale(cr, 1 / sx, 1 / sy);
        cairo_mask_surface(cr, mask, left, top);
    } else {
        cairo_translate(cr, x - radius, y - radius);
        cairo_scale(cr, 2 * radius / GLOW_SIZE, 2 * radius / GLOW_SIZE);
        cairo_pattern_t *pattern = cairo_pattern_create_for_surface(C.glow);
        cairo_pattern_set_filter(pattern, CAIRO_FILTER_BILINEAR);
        cairo_mask(cr, pattern);
        cairo_pattern_destroy(pattern);
    }
    cairo_restore(cr);
}

void bl_rect(double x, double y, double w, double h, uint32_t colour, double alpha) {
    if (!C.cr || !(alpha > 0) || !finite2(x, y) || !finite2(w, h) || w == 0 || h == 0) return;
    double x0 = fmin(x, x + w), x1 = fmax(x, x + w), y0 = fmin(y, y + h), y1 = fmax(y, y + h);
    if (!visible_box(x0, y0, x1, y1)) return;
    x0 = fmax(x0, -1);
    y0 = fmax(y0, -1);
    x1 = fmin(x1, C.width + 1.0);
    y1 = fmin(y1, C.height + 1.0);
    cairo_new_path(C.cr);
    cairo_rectangle(C.cr, x0, y0, x1 - x0, y1 - y0);
    set_colour(C.cr, colour, alpha);
    cairo_fill(C.cr);
}

static void draw_text(double x, double y, double size, uint32_t colour, double alpha, int32_t align,
                      const uint8_t *text, size_t n) {
    if (!C.cr || !n || !(alpha > 0) || !(size > 0) || size > 4096 || !finite2(x, y)) return;
    if (y - size * 2 > C.height || y + size < 0) return;
    size_t len;
    const char *utf8 = clean_text(text, n, &len);
    if (!utf8) return;
    cairo_set_font_size(C.cr, size);
    cairo_scaled_font_t *font = cairo_get_scaled_font(C.cr);
    cairo_glyph_t *glyphs = NULL;
    int count = 0;
    if (cairo_scaled_font_text_to_glyphs(font, 0, 0, utf8, (int)len, &glyphs, &count, NULL, NULL, NULL) ||
        count == 0) {
        if (glyphs) cairo_glyph_free(glyphs);
        return;
    }
    cairo_text_extents_t ext;
    cairo_scaled_font_glyph_extents(font, glyphs, count, &ext);
    double dx = x - (align == 1 ? ext.x_advance / 2 : align == 2 ? ext.x_advance : 0);
    if (visible_box(dx + ext.x_bearing, y + ext.y_bearing, dx + ext.x_bearing + ext.width,
                    y + ext.y_bearing + ext.height)) {
        for (int i = 0; i < count; i++) {
            glyphs[i].x += dx;
            glyphs[i].y += y;
        }
        set_colour(C.cr, colour, alpha);
        cairo_show_glyphs(C.cr, glyphs, count);
    }
    cairo_glyph_free(glyphs);
}

void bl_text(double x, double y, double size, uint32_t colour, double alpha, int32_t align, const uint8_t *text,
             size_t n) {
    draw_text(x, y, size, colour, alpha, align, text, n);
}

void bl_date(double x, double y, double size, uint32_t colour, int64_t timestamp, const uint8_t *format, size_t n) {
    if (!C.cr || !n) return;
    char *fmt = copy_bytes(format, n);
    if (!fmt) return;
    time_t t = (time_t)timestamp;
    struct tm tm;
    char out[1024];
    size_t len = localtime_r(&t, &tm) ? strftime(out, sizeof out, fmt, &tm) : 0;
    free(fmt);
    if (len) draw_text(x, y, size, colour, 1.0, 0, (const uint8_t *)out, len);
}

int32_t bl_image(const uint8_t *path, size_t n, double x, double y, double w, double h, uint32_t tint, double alpha) {
    if (!C.cr || !n) return 0;
    char *p = copy_bytes(path, n);
    if (!p) return 0;
    image *it = find_image(p);
    free(p);
    if (!it || !it->ok) return 0;
    if (!finite2(x, y) || !finite2(w, h)) return 1;
    if (w <= 0 && h <= 0) {
        w = it->width;
        h = it->height;
    } else if (w <= 0) {
        w = h * it->width / it->height;
    } else if (h <= 0) {
        h = w * it->height / it->width;
    }
    if (!(alpha > 0) || !visible_box(x, y, x + w, y + h) || w > CULL_MARGIN * 8 || h > CULL_MARGIN * 8) return 1;
    double sx = (double)C.pw / C.width, sy = (double)C.ph / C.height;
    cairo_surface_t *level = tinted(it, level_for(it, w * sx, h * sy), tint & 0xffffff);
    int lw = cairo_image_surface_get_width(level), lh = cairo_image_surface_get_height(level);
    cairo_t *cr = C.cr;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, w / lw, h / lh);
    cairo_set_source_surface(cr, level, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_new_path(cr);
    cairo_rectangle(cr, 0, 0, lw, lh);
    if (alpha >= 1) {
        cairo_fill(cr);
    } else {
        cairo_clip(cr);
        cairo_paint_with_alpha(cr, alpha);
    }
    cairo_restore(cr);
    return 1;
}

int32_t bl_shot(void) {
    if (!C.surface) {
        diag("no frame to screenshot");
        return 0;
    }
    char name[32];
    struct stat st;
    int number = 1;
    for (; number < 10000; number++) {
        snprintf(name, sizeof name, "bloodline-%04d.png", number);
        if (stat(name, &st) != 0) break;
    }
    if (number == 10000) {
        diag("no free screenshot name (bloodline-0001.png to bloodline-9999.png exist)");
        return 0;
    }
    int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        diag("cannot write '%s': %s", name, strerror(errno));
        return 0;
    }
    cairo_surface_flush(C.surface);
    int ok = write_png(fd, cairo_image_surface_get_data(C.surface), cairo_image_surface_get_stride(C.surface),
                       C.transparent);
    if (close(fd) != 0 && ok) {
        diag("cannot write '%s': %s", name, strerror(errno));
        ok = 0;
    }
    if (ok) diag("wrote screenshot %s", name);
    else unlink(name);
    return ok;
}

int32_t bl_present(void) {
    if (!C.open || !C.surface) return 0;
    if (C.failed) return 0;
    C.frame++;
    cairo_surface_flush(C.surface);
    unsigned char *pixels = cairo_image_surface_get_data(C.surface);
    int stride = cairo_image_surface_get_stride(C.surface);
    switch (C.sink) {
    case SINK_WINDOW: {
        if (SDL_UpdateTexture(C.texture, NULL, pixels, stride) != 0 || SDL_RenderClear(C.renderer) != 0 ||
            SDL_RenderCopy(C.renderer, C.texture, NULL, NULL) != 0) {
            diag("cannot show frame: %s", SDL_GetError());
            C.failed = 1;
            return 0;
        }
        SDL_RenderPresent(C.renderer);
        int resized;
        if (!sync_window_size(&resized)) return 0;
        if (resized) C.pending_resize = 1;
        return 1;
    }
    case SINK_PNG:
        memcpy(C.last, pixels, (size_t)stride * (size_t)C.ph);
        C.last_transparent = C.transparent;
        C.presented = 1;
        return 1;
    case SINK_PPM:
    case SINK_MP4: {
        size_t header = 0;
        if (C.sink == SINK_PPM) header = (size_t)snprintf((char *)C.rgb, 64, "P6\n%d %d\n255\n", C.pw, C.ph);
        pack_rgb(pixels, stride, C.rgb + header);
        if (!write_all(C.fd, C.rgb, header + (size_t)C.pw * (size_t)C.ph * 3)) {
            int error = errno;
            C.failed = 1;
            if (C.sink == SINK_MP4) {
                close(C.fd);
                C.fd = -1;
                if (reap()) diag("ffmpeg stopped reading frames");
            } else {
                diag("cannot write frame: %s", strerror(error));
            }
            return 0;
        }
        C.presented = 1;
        return 1;
    }
    }
    return 0;
}

int32_t bl_close(void) {
    if (!C.open) return 1;
    int ok = !C.failed;
    switch (C.sink) {
    case SINK_WINDOW:
        close_window();
        break;
    case SINK_PNG:
        if (C.fd >= 0 && ok) {
            if (!C.presented) {
                diag("no frame was presented; nothing to write");
                ok = 0;
            } else {
                ok = write_png(C.fd, C.last, cairo_image_surface_get_stride(C.surface), C.last_transparent);
            }
        }
        break;
    case SINK_PPM:
    case SINK_MP4:
        break;
    }
    if (C.fd >= 0 && C.own_fd && close(C.fd) != 0 && ok) {
        diag("cannot finish output: %s", strerror(errno));
        ok = 0;
    }
    C.fd = -1;
    if (C.child >= 0 && !reap()) ok = 0;
    restore_signals();
    if (C.cr) cairo_destroy(C.cr);
    if (C.surface) cairo_surface_destroy(C.surface);
    C.cr = NULL;
    C.surface = NULL;
    free(C.rgb);
    free(C.last);
    C.rgb = NULL;
    C.last = NULL;
    free_images();
    if (C.font) cairo_font_face_destroy(C.font);
    C.font = NULL;
    free_glows();
    if (C.glow) cairo_surface_destroy(C.glow);
    C.glow = NULL;
    C.open = 0;
    C.width = C.height = C.pw = C.ph = 0;
    C.pending_resize = 0;
    C.wheel = 0;
    C.cairo_reported = 0;
    return ok;
}
