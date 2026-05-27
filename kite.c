#define TB_IMPL
#include "termbox2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <pwd.h>

#define tb_runewidth tb_wcwidth 

#define MAX_LINES 1024
#define MAX_COLS 1024 
#define MAX_WINDOWS 2
#define CONFIG_FILE ".kiterc"
#define TAB_SPACES 4

typedef enum { MODE_NORMAL, MODE_INSERT } ViMode;

typedef struct {
    uint16_t frame_active;
    uint16_t frame_inactive;
    uint16_t bg;
    uint16_t text;
    uint16_t linenum_active;
    uint16_t linenum_pasv;
    uint16_t status_bg;
    uint16_t status_fg;
    uint16_t alert_bg;
    uint16_t alert_fg;
    uint16_t accent;
} Theme;

typedef struct {
    char buffer[MAX_LINES][MAX_COLS];
    int line_lengths[MAX_LINES]; 
    int cursor_x;                
    int cursor_y;
    int target_visual_x;
    int row_offset; 
    int max_line_used;
    int is_open;
    int is_dirty; 
    char filename[256];
} Window;

Window windows[MAX_WINDOWS];
int active_win = 0;
int total_windows = 1;
int save_pending = 0; 
int editor_running = 1;
int menu_active = 0;
int themes_expanded = 0;
int mouse_x = 0;
int mouse_y = 0;

Theme themes[] = {
    {TB_BLUE, TB_MAGENTA | TB_BOLD, TB_DEFAULT, TB_WHITE, TB_BLUE | TB_BOLD, TB_CYAN | TB_BOLD, TB_BLUE, TB_WHITE | TB_BOLD, TB_RED, TB_WHITE | TB_BOLD, TB_BLUE},
    {TB_GREEN, TB_BLACK, TB_DEFAULT, TB_GREEN, TB_GREEN | TB_BOLD, TB_BLACK, TB_GREEN, TB_BLACK | TB_BOLD, TB_GREEN, TB_BLACK, TB_GREEN},
    {TB_MAGENTA, TB_BLUE, TB_DEFAULT, TB_CYAN, TB_MAGENTA | TB_BOLD, TB_BLUE, TB_MAGENTA, TB_WHITE | TB_BOLD, TB_CYAN, TB_BLACK, TB_MAGENTA}
};
const char *theme_names[] = {"1. Default Blue", "2. Matrix Green", "3. Cyberpunk Magenta"};
int current_theme_idx = 0;

ViMode current_mode = MODE_INSERT; 

int get_utf8_char_len(const char *str) {
    if (!str || *str == '\0') return 0;
    unsigned char ch = (unsigned char)*str;
    if (ch < 0x80) return 1;
    if ((ch & 0xE0) == 0xC0) {
        if ((unsigned char)str[1] == '\0' || ((unsigned char)str[1] & 0xC0) != 0x80) return 1;
        if (ch < 0xC2) return 1;
        return 2;
    }
    if ((ch & 0xE0) == 0xE0) {
        if ((unsigned char)str[1] == '\0' || ((unsigned char)str[1] & 0xC0) != 0x80) return 1;
        if ((unsigned char)str[2] == '\0' || ((unsigned char)str[2] & 0xC0) != 0x80) return 1;
        if (ch == 0xE0 && (unsigned char)str[1] < 0xA0) return 1;
        if (ch == 0xED && (unsigned char)str[1] >= 0xA0) return 1;
        return 3;
    }
    if ((ch & 0xF8) == 0xF0) {
        if ((unsigned char)str[1] == '\0' || ((unsigned char)str[1] & 0xC0) != 0x80) return 1;
        if ((unsigned char)str[2] == '\0' || ((unsigned char)str[2] & 0xC0) != 0x80) return 1;
        if ((unsigned char)str[3] == '\0' || ((unsigned char)str[3] & 0xC0) != 0x80) return 1;
        if (ch == 0xF0 && (unsigned char)str[1] < 0x90) return 1;
        if (ch == 0xF4 && (unsigned char)str[1] >= 0x90) return 1;
        if (ch > 0xF4) return 1;
        return 4;
    }
    return 1; 
}

int safe_tb_utf8_char_to_unicode(uint32_t *dst, const char *src, int max_bytes) {
    if (max_bytes <= 0 || !src || *src == '\0') {
        *dst = 0;
        return 0;
    }
    int expected_len = get_utf8_char_len(src);
    if (expected_len > max_bytes) {
        *dst = (unsigned char)*src;
        return 1;
    }
    uint32_t res = 0;
    int parsed_len = tb_utf8_char_to_unicode(&res, src);
    if (parsed_len != expected_len || res > 0x10FFFF || (res >= 0xD800 && res <= 0xDFFF)) {
        *dst = (unsigned char)*src;
        return 1;
    }
    *dst = res;
    return parsed_len;
}

int get_byte_pos_from_char_idx(const char *str, int char_target) {
    int byte_pos = 0;
    int current_cells = 0;
    int len = strlen(str);
    while (str[byte_pos] != '\0' && current_cells < char_target && byte_pos < len) {
        uint32_t uni_codepoint;
        int u_len = safe_tb_utf8_char_to_unicode(&uni_codepoint, &str[byte_pos], len - byte_pos);
        if (u_len <= 0) break;
        byte_pos += u_len;
        current_cells += tb_runewidth(uni_codepoint);
    }
    return byte_pos;
}

int get_char_idx_from_byte_pos(const char *str, int byte_target) {
    int byte_pos = 0;
    int visual_cells = 0;
    int len = strlen(str);
    if (byte_target > len) byte_target = len;
    while (str[byte_pos] != '\0' && byte_pos < byte_target) {
        uint32_t uni_codepoint;
        int u_len = safe_tb_utf8_char_to_unicode(&uni_codepoint, &str[byte_pos], len - byte_pos);
        if (u_len <= 0) break;
        byte_pos += u_len;
        visual_cells += tb_runewidth(uni_codepoint); 
    }
    return visual_cells;
}

void update_target_visual_x(Window *win) {
    win->target_visual_x = get_char_idx_from_byte_pos(win->buffer[win->cursor_y], win->cursor_x);
}

void resolve_path(const char *src, char *dest, size_t dest_len) {
    if (src[0] == '~') {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_dir) {
            if (src[1] == '\0') {
                strncpy(dest, pw->pw_dir, dest_len - 1);
            } else if (src[1] == '/') {
                snprintf(dest, dest_len, "%s%s", pw->pw_dir, src + 1);
            } else {
                strncpy(dest, src, dest_len - 1);
            }
            dest[dest_len - 1] = '\0';
            return;
        }
    }
    strncpy(dest, src, dest_len - 1);
    dest[dest_len - 1] = '\0';
}

void get_config_path(char *dest, size_t dest_len) {
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_dir) {
        snprintf(dest, dest_len, "%s/%s", pw->pw_dir, CONFIG_FILE);
    } else {
        strncpy(dest, CONFIG_FILE, dest_len - 1);
        dest[dest_len - 1] = '\0';
    }
}

void load_config() {
    char config_path[256];
    get_config_path(config_path, sizeof(config_path));
    FILE *f = fopen(config_path, "r");
    if (!f) return;

    int saved_idx = 0;
    if (fscanf(f, "theme=%d", &saved_idx) == 1) {
        int total_themes = sizeof(themes) / sizeof(themes[0]);
        if (saved_idx >= 0 && saved_idx < total_themes) {
            current_theme_idx = saved_idx;
        }
    }
    fclose(f);
}

void save_config() {
    char config_path[256];
    get_config_path(config_path, sizeof(config_path));
    FILE *f = fopen(config_path, "w");
    if (!f) return;

    fprintf(f, "theme=%d\n", current_theme_idx);
    fclose(f);
}

void load_file(int idx, const char *filename) {
    memset(&windows[idx], 0, sizeof(Window));
    char actual_path[256];
    resolve_path(filename, actual_path, sizeof(actual_path));
    
    strncpy(windows[idx].filename, actual_path, sizeof(windows[idx].filename) - 1);
    windows[idx].is_open = 1;
    windows[idx].is_dirty = 0;

    FILE *f = fopen(actual_path, "r");
    if (!f) return; 

    int line = 0;
    int col = 0;
    int ch;
    while ((ch = fgetc(f)) != EOF && line < MAX_LINES) {
        if (ch == '\n') {
            windows[idx].line_lengths[line] = col;
            windows[idx].buffer[line][col] = '\0';
            line++;
            col = 0;
        } else if (ch != '\r' && col < MAX_COLS - 1) {
            windows[idx].buffer[line][col] = (char)ch;
            col++;
        }
    }
    if (col > 0 && line < MAX_LINES) {
        windows[idx].line_lengths[line] = col;
        windows[idx].buffer[line][col] = '\0';
    } else if (line > 0 && col == 0) {
        line--; 
    }
    windows[idx].max_line_used = line;
    fclose(f);
    
    windows[idx].cursor_x = 0;
    windows[idx].cursor_y = 0;
    windows[idx].target_visual_x = 0;
}

void save_file(Window *win) {
    FILE *f = fopen(win->filename, "w");
    if (!f) return;
    for (int i = 0; i <= win->max_line_used; i++) {
        for (int j = 0; j < win->line_lengths[i]; j++) {
            fputc(win->buffer[i][j], f);
        }
        fputc('\n', f);
    }
    fclose(f);
    win->is_dirty = 0;
}

void check_scroll(Window *win, int visible_height) {
    if (win->cursor_y < win->row_offset) {
        win->row_offset = win->cursor_y;
    }
    if (win->cursor_y >= win->row_offset + visible_height) {
        win->row_offset = win->cursor_y - visible_height + 1;
    }
}

static const char *c_keywords[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if", "int",
    "long", "register", "return", "short", "signed", "sizeof", "static",
    "struct", "switch", "typedef", "union", "unsigned", "void", "volatile",
    "while", "uint32_t", "uint16_t", "uint8_t", "size_t", "NULL", "#include",
    "#define", "#ifdef", "#ifndef", "#endif", "static", "inline"
};

int is_c_file(const char *filename) {
    size_t len = strlen(filename);
    if (len < 3) return 0;
    return (strcmp(filename + len - 2, ".c") == 0 || strcmp(filename + len - 2, ".h") == 0);
}

void draw_menu(int width, int height) {
    Theme active_theme = themes[current_theme_idx];
    
    int m_width = 44;
    int m_height = themes_expanded ? 21 : 16;
    int start_x = (width - m_width) / 2;
    int start_y = (height - m_height) / 2;

    for (int y = start_y; y < start_y + m_height; y++) {
        for (int x = start_x; x < start_x + m_width; x++) {
            tb_set_cell(x, y, ' ', active_theme.text, active_theme.bg);
        }
    }

    uint16_t border_color = active_theme.frame_active;
    tb_set_cell(start_x, start_y, 0x256d, border_color, active_theme.bg);
    tb_set_cell(start_x + m_width - 1, start_y, 0x256e, border_color, active_theme.bg);
    tb_set_cell(start_x, start_y + m_height - 1, 0x256f, border_color, active_theme.bg);
    tb_set_cell(start_x + m_width - 1, start_y + m_height - 1, 0x2570, border_color, active_theme.bg);

    for (int x = start_x + 1; x < start_x + m_width - 1; x++) {
        tb_set_cell(x, start_y, 0x2500, border_color, active_theme.bg);
        tb_set_cell(x, start_y + m_height - 1, 0x2500, border_color, active_theme.bg);
    }
    for (int y = start_y + 1; y < start_y + m_height - 1; y++) {
        tb_set_cell(start_x, y, 0x2502, border_color, active_theme.bg);
        tb_set_cell(start_x + m_width - 1, y, 0x2502, border_color, active_theme.bg);
    }

    const char *ascii_art[] = {
        "░██       ░██   ░██               ",
        "░██             ░██               ",
        "░██    ░██░██░████████  ░███████  ",
        "░██   ░██ ░██   ░██    ░██    ░██ ",
        "░███████  ░██   ░██    ░█████████ ",
        "░██   ░██ ░██   ░██    ░██        ",
        "░██    ░██░██    ░████  ░███████  "
    };

    int ascii_start_x = start_x + (m_width - 34) / 2;
    for (int idx = 0; idx < 7; idx++) {
        tb_print(ascii_start_x, start_y + 2 + idx, active_theme.accent | TB_BOLD, active_theme.bg, ascii_art[idx]);
    }

    int label_x = start_x + (m_width - 6) / 2;
    int label_y = start_y + 11;
    int is_hovered = (mouse_x >= label_x && mouse_x < label_x + 6 && mouse_y == label_y);
    uint16_t label_color = is_hovered ? active_theme.accent : active_theme.text;

    tb_print(label_x, label_y, label_color | TB_UNDERLINE, active_theme.bg, "themes");

    if (themes_expanded) {
        for (int t = 0; t < 3; t++) {
            int entry_x = start_x + 6;
            int entry_y = start_y + 13 + t;
            uint16_t entry_color = (current_theme_idx == t) ? (active_theme.accent | TB_BOLD) : active_theme.text;
            if (mouse_x >= entry_x && mouse_x < entry_x + 24 && mouse_y == entry_y) {
                entry_color = active_theme.accent;
            }
            tb_print(entry_x, entry_y, entry_color, active_theme.bg, theme_names[t]);
        }
    }

    char footer[64];
    snprintf(footer, sizeof(footer), " [ ESC: Close Menu ] ");
    tb_print(start_x + (m_width - strlen(footer)) / 2, start_y + m_height - 2, active_theme.frame_inactive, active_theme.bg, footer);
}

void draw_editor() {
    tb_clear();
    
    int width = tb_width();
    int height = tb_height();
    int status_row = height - 1;
    int win_width = width / total_windows;
    int visible_height = height - 3; 

    Theme active_theme = themes[current_theme_idx];

    for (int pass = 0; pass < 2; pass++) {
        for (int w = 0; w < total_windows; w++) {
            Window *win = &windows[w];
            if (!win->is_open) continue;

            int is_current_active = (w == active_win);
            if ((pass == 0 && is_current_active) || (pass == 1 && !is_current_active)) {
                continue;
            }

            check_scroll(win, visible_height);

            int start_col = w * win_width;
            int end_col = (w == total_windows - 1) ? width : (w + 1) * win_width;
            
            int line_num_width = 5; 
            int start_y = 1;        
            int end_y = height - 2; 
            int start_x = start_col + line_num_width + 1;
            int end_x = end_col - 2;

            uint16_t frame_color = is_current_active ? active_theme.frame_active : active_theme.frame_inactive;
            uint16_t linenum_color = is_current_active ? active_theme.linenum_active : active_theme.linenum_pasv;

            tb_set_cell(start_col, 0, 0x256d, frame_color, active_theme.bg); 
            for (int x = start_col + 1; x < end_col - 1; x++) {
                tb_set_cell(x, 0, 0x2500, frame_color, active_theme.bg); 
            }
            tb_set_cell(end_col - 1, 0, 0x256e, frame_color, active_theme.bg); 

            for (int y = start_y; y <= end_y; y++) {
                tb_set_cell(start_col, y, 0x2502, frame_color, active_theme.bg); 
                tb_set_cell(end_col - 1, y, 0x2502, frame_color, active_theme.bg); 
            }

            tb_set_cell(start_col, height - 2, 0x256f, frame_color, active_theme.bg); 
            for (int x = start_col + 1; x < end_col - 1; x++) {
                tb_set_cell(x, height - 2, 0x2500, frame_color, active_theme.bg); 
            }
            tb_set_cell(end_col - 1, height - 2, 0x2570, frame_color, active_theme.bg); 

            int highlight_active = is_c_file(win->filename);

            for (int i = 0; i < visible_height; i++) {
                int file_line_idx = win->row_offset + i;
                char num_str[16];
                
                if (file_line_idx <= win->max_line_used) {
                    snprintf(num_str, sizeof(num_str), " %3d  ", file_line_idx + 1);
                    tb_print(start_col + 1, i + start_y, linenum_color, active_theme.bg, num_str);

                    int byte_offset = 0;
                    int screen_cell = 0;
                    char *line_ptr = win->buffer[file_line_idx];
                    int current_line_len = win->line_lengths[file_line_idx];

                    uint16_t cell_colors[MAX_COLS];
                    for (int c = 0; c < MAX_COLS; c++) {
                        cell_colors[c] = active_theme.text;
                    }

                    if (highlight_active) {
                        int bo = 0;
                        int co = 0;
                        int in_string = 0;
                        int in_char = 0;
                        int in_comment = 0;

                        while (bo < current_line_len) {
                            uint32_t uni;
                            int step = safe_tb_utf8_char_to_unicode(&uni, &line_ptr[bo], current_line_len - bo);
                            if (step <= 0) break;

                            if (in_comment) {
                                cell_colors[co] = TB_GREEN;
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }
                            if (in_string) {
                                cell_colors[co] = TB_YELLOW;
                                if (uni == '"' && (bo == 0 || line_ptr[bo - 1] != '\\')) {
                                    in_string = 0;
                                }
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }
                            if (in_char) {
                                cell_colors[co] = TB_YELLOW;
                                if (uni == '\'' && (bo == 0 || line_ptr[bo - 1] != '\\')) {
                                    in_char = 0;
                                }
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }

                            if (uni == '/' && bo + 1 < current_line_len && line_ptr[bo + 1] == '/') {
                                in_comment = 1;
                                cell_colors[co] = TB_GREEN;
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }

                            if (uni == '"') {
                                in_string = 1;
                                cell_colors[co] = TB_YELLOW;
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }
                            if (uni == '\'') {
                                in_char = 1;
                                cell_colors[co] = TB_YELLOW;
                                bo += step;
                                co += tb_runewidth(uni);
                                continue;
                            }

                            if ((uni >= 'a' && uni <= 'z') || (uni >= 'A' && uni <= 'Z') || (uni >= '0' && uni <= '9') || uni == '_' || uni == '#') {
                                int word_bytes = 0;
                                int word_cells = 0;
                                char word[64];
                                int tmp_bo = bo;
                                int tmp_co = co;

                                while (tmp_bo < current_line_len) {
                                    uint32_t wuni;
                                    int wstep = safe_tb_utf8_char_to_unicode(&wuni, &line_ptr[tmp_bo], current_line_len - tmp_bo);
                                    if (wstep <= 0) break;
                                    if ((wuni >= 'a' && wuni <= 'z') || (wuni >= 'A' && wuni <= 'Z') || (wuni >= '0' && wuni <= '9') || wuni == '_' || wuni == '#') {
                                        if (word_bytes + wstep < 63) {
                                            memcpy(&word[word_bytes], &line_ptr[tmp_bo], wstep);
                                            word_bytes += wstep;
                                        }
                                        word_cells += tb_runewidth(wuni);
                                        tmp_bo += wstep;
                                    } else {
                                        break;
                                    }
                                }
                                word[word_bytes] = '\0';

                                int is_kw = 0;
                                size_t kw_count = sizeof(c_keywords) / sizeof(c_keywords[0]);
                                for (size_t k = 0; k < kw_count; k++) {
                                    if (strcmp(word, c_keywords[k]) == 0) {
                                        is_kw = 1;
                                        break;
                                    }
                                }

                                uint16_t color_to_apply = active_theme.text;
                                if (is_kw) {
                                    color_to_apply = TB_CYAN | TB_BOLD;
                                } else if (word[0] >= '0' && word[0] <= '9') {
                                    color_to_apply = TB_RED;
                                }

                                for (int cell_idx = 0; cell_idx < word_cells; cell_idx++) {
                                    if (co + cell_idx < MAX_COLS) {
                                        cell_colors[co + cell_idx] = color_to_apply;
                                    }
                                }

                                bo = tmp_bo;
                                co = tmp_co + word_cells;
                            } else {
                                bo += step;
                                co += tb_runewidth(uni);
                            }
                        }
                    }

                    byte_offset = 0;
                    screen_cell = 0;
                    while (byte_offset < current_line_len) {
                        uint32_t uni_codepoint;
                        int u_len = safe_tb_utf8_char_to_unicode(&uni_codepoint, &line_ptr[byte_offset], current_line_len - byte_offset);
                        if (u_len <= 0) break;

                        if ((screen_cell + start_x) < end_x) {
                            tb_set_cell(screen_cell + start_x, i + start_y, uni_codepoint, cell_colors[screen_cell], active_theme.bg);
                        }
                        byte_offset += u_len;
                        screen_cell += tb_runewidth(uni_codepoint); 
                    }
                } else {
                    snprintf(num_str, sizeof(num_str), "   ~  ");
                    tb_print(start_col + 1, i + start_y, linenum_color, active_theme.bg, num_str);
                }
            }
        }
    }

    Window *curr = &windows[active_win];

    if (save_pending) {
        for (int x = 0; x < width; x++) tb_set_cell(x, status_row, ' ', active_theme.alert_fg, active_theme.alert_bg);
        char confirmation_msg[512];
        snprintf(confirmation_msg, sizeof(confirmation_msg), 
                 " CONFIRM SAVE: Press CTRL+S again to write to [Window %d] -> %s", 
                 active_win + 1, curr->filename);
        tb_print(0, status_row, active_theme.alert_fg, active_theme.alert_bg, confirmation_msg);
    } else {
        for (int x = 0; x < width; x++) tb_set_cell(x, status_row, ' ', active_theme.status_fg, active_theme.status_bg);
        
        char status_left[256];
        snprintf(status_left, sizeof(status_left), " [%s] Win %d/%d: %s%s | Lines: %d", 
                 (current_mode == MODE_NORMAL) ? "NORMAL" : "INSERT",
                 active_win + 1, total_windows, curr->filename, curr->is_dirty ? " *" : "", curr->max_line_used + 1);
        tb_print(0, status_row, active_theme.status_fg, active_theme.status_bg, status_left);
        
        char status_right[256];
        snprintf(status_right, sizeof(status_right), "Ln %d, Col %d | Ctrl+S: Save | Ctrl+Q: Exit", 
                 curr->cursor_y + 1, get_char_idx_from_byte_pos(curr->buffer[curr->cursor_y], curr->cursor_x) + 1);
        int right_len = strlen(status_right);
        if (width > right_len) {
            tb_print(width - right_len, status_row, active_theme.status_fg, active_theme.status_bg, status_right);
        }
    }
    
    int active_win_width = width / total_windows;
    int active_start_col = active_win * active_win_width;
    int visual_col_offset = get_char_idx_from_byte_pos(curr->buffer[curr->cursor_y], curr->cursor_x);

    if (menu_active) {
        draw_menu(width, height);
        tb_set_cursor(TB_CAP_HIDE_CURSOR, TB_CAP_HIDE_CURSOR);
    } else {
        tb_set_cursor(visual_col_offset + active_start_col + 5 + 1, (curr->cursor_y - curr->row_offset) + 1);
    }
    tb_present();
}

int process_exit_checks() {
    int width = tb_width();
    int height = tb_height();
    int status_row = height - 1;
    Theme active_theme = themes[current_theme_idx];

    for (int w = 0; w < total_windows; w++) {
        Window *win = &windows[w];
        if (win->is_open && win->is_dirty) {
            draw_editor();
            for (int x = 0; x < width; x++) tb_set_cell(x, status_row, ' ', active_theme.alert_fg, active_theme.alert_bg);

            char prompt_msg[512];
            snprintf(prompt_msg, sizeof(prompt_msg), 
                     " WARNING: [Window %d] (%s) has unsaved changes! Save before exiting? (Y/N)", 
                     w + 1, win->filename);
            tb_print(0, status_row, active_theme.alert_fg, active_theme.alert_bg, prompt_msg);
            tb_set_cursor(strlen(prompt_msg) + 1, status_row);
            tb_present();

            struct tb_event click_ev;
            int response_captured = 0;
            while (!response_captured && tb_poll_event(&click_ev) == TB_OK) {
                if (click_ev.type == TB_EVENT_KEY) {
                    if (click_ev.ch == 'y' || click_ev.ch == 'Y') {
                        save_file(win);
                        response_captured = 1;
                    } else if (click_ev.ch == 'n' || click_ev.ch == 'N') {
                        response_captured = 1;
                    }
                }
            }
        }
    }
    return 1; 
}

void prompt_open_file() {
    if (total_windows >= MAX_WINDOWS) return; 
    int width = tb_width();
    int height = tb_height();
    int status_row = height - 1;
    
    for (int x = 0; x < width; x++) tb_set_cell(x, status_row, ' ', TB_WHITE, TB_BLACK);
    tb_print(0, status_row, TB_WHITE, TB_BLACK, " Open Second File Path: ");
    tb_set_cursor(24, status_row);
    tb_present();

    char path[256];
    int len = 0;
    memset(path, 0, sizeof(path));

    struct tb_event ev;
    while (tb_poll_event(&ev) == TB_OK) {
        if (ev.type == TB_EVENT_KEY) {
            if (ev.key == TB_KEY_ENTER) {
                if (len > 0) {
                    load_file(1, path);
                    total_windows = 2;
                    active_win = 1; 
                }
                break;
            } else if (ev.key == TB_KEY_ESC) {
                break;
            } else if (ev.key == TB_KEY_BACKSPACE || ev.key == TB_KEY_BACKSPACE2) {
                if (len > 0) path[--len] = '\0';
            } else if (ev.ch != 0 && len < 255) {
                path[len++] = (char)ev.ch;
            }
            for (int x = 24; x < width; x++) tb_set_cell(x, status_row, ' ', TB_WHITE, TB_BLACK);
            tb_print(24, status_row, TB_WHITE, TB_BLACK, path);
            tb_set_cursor(24 + len, status_row);
            tb_present();
        }
    }
}

void handle_mouse_click(int mx, int my) {
    int width = tb_width();
    int height = tb_height();

    if (menu_active) {
        int m_width = 44;
        int m_height = themes_expanded ? 21 : 16;
        int start_x = (width - m_width) / 2;
        int start_y = (height - m_height) / 2;

        int label_x = start_x + (m_width - 6) / 2;
        int label_y = start_y + 11;

        if (mx >= label_x && mx < label_x + 6 && my == label_y) {
            themes_expanded = !themes_expanded;
            return;
        }

        if (themes_expanded) {
            for (int t = 0; t < 3; t++) {
                int entry_x = start_x + 6;
                int entry_y = start_y + 13 + t;
                if (mx >= entry_x && mx < entry_x + 24 && my == entry_y) {
                    current_theme_idx = t;
                    save_config(); 
                    break;
                }
            }
        }
        return;
    }

    int win_width = width / total_windows;
    int clicked_win = 0;
    if (total_windows > 1) {
        if (mx >= win_width) clicked_win = 1;
    }
    
    if (active_win != clicked_win) save_pending = 0;
    
    active_win = clicked_win; 
    Window *win = &windows[active_win];

    int visible_height = height - 3;
    int local_char_x = mx - (active_win * win_width) - 6; 
    int local_y = (my - 1) + win->row_offset;                           

    if (local_y < win->row_offset) local_y = win->row_offset;
    if (local_y > win->max_line_used) local_y = win->max_line_used;
    if (local_y >= win->row_offset + visible_height) local_y = win->row_offset + visible_height - 1;
    win->cursor_y = local_y;

    if (local_char_x < 0) local_char_x = 0;
    
    int target_byte = get_byte_pos_from_char_idx(win->buffer[win->cursor_y], local_char_x);
    if (target_byte > win->line_lengths[win->cursor_y]) {
        target_byte = win->line_lengths[win->cursor_y];
    }
    win->cursor_x = target_byte;
    update_target_visual_x(win);
}

void cursor_left(Window *win) {
    if (win->cursor_x > 0) {
        int initial_x = win->cursor_x;
        do {
            win->cursor_x--;
        } while (win->cursor_x > 0 && ((win->buffer[win->cursor_y][win->cursor_x] & 0xC0) == 0x80));
        
        uint32_t dummy;
        int valid_len = safe_tb_utf8_char_to_unicode(&dummy, &win->buffer[win->cursor_y][win->cursor_x], initial_x - win->cursor_x);
        if (win->cursor_x + valid_len != initial_x) {
            win->cursor_x = initial_x - 1;
        }
        update_target_visual_x(win);
    } else if (win->cursor_y > 0) {
        win->cursor_y--;
        win->cursor_x = win->line_lengths[win->cursor_y];
        update_target_visual_x(win);
    }
}

void cursor_right(Window *win) {
    if (win->cursor_x < win->line_lengths[win->cursor_y]) {
        uint32_t dummy;
        int next_len = safe_tb_utf8_char_to_unicode(&dummy, &win->buffer[win->cursor_y][win->cursor_x], win->line_lengths[win->cursor_y] - win->cursor_x);
        if (next_len <= 0) next_len = 1;
        win->cursor_x += next_len;
        update_target_visual_x(win);
    } else if (win->cursor_y < win->max_line_used) {
        win->cursor_y++;
        win->cursor_x = 0;
        update_target_visual_x(win);
    }
}

void cursor_up(Window *win) {
    if (win->cursor_y > 0) {
        win->cursor_y--;
        win->cursor_x = get_byte_pos_from_char_idx(win->buffer[win->cursor_y], win->target_visual_x);
        if (win->cursor_x > win->line_lengths[win->cursor_y]) {
            win->cursor_x = win->line_lengths[win->cursor_y];
        }
    }
}

void cursor_down(Window *win) {
    if (win->cursor_y < win->max_line_used) {
        win->cursor_y++;
        win->cursor_x = get_byte_pos_from_char_idx(win->buffer[win->cursor_y], win->target_visual_x);
        if (win->cursor_x > win->line_lengths[win->cursor_y]) {
            win->cursor_x = win->line_lengths[win->cursor_y];
        }
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printf("Usage: %s <filename>\n", argv[0]);
        return 1;
    }

    load_config();

    if (tb_init() != 0) {
        fprintf(stderr, "Failed to initialize Termbox2\n");
        return 1;
    }
    
    tb_set_input_mode(TB_INPUT_CURRENT | TB_INPUT_MOUSE);

    load_file(0, argv[1]);
    memset(&windows[1], 0, sizeof(Window)); 

    draw_editor();

    struct tb_event ev;
    while (editor_running) {
        int poll_status = tb_poll_event(&ev);
        
        if (poll_status < 0) {
            draw_editor();
            continue;
        }

        Window *win = &windows[active_win];
        int intentional_save_press = 0;

        if (ev.type == TB_EVENT_RESIZE) {
            draw_editor();
            continue;
        }

        if (ev.type == TB_EVENT_MOUSE) {
            mouse_x = ev.x;
            mouse_y = ev.y;
            if (ev.key == TB_KEY_MOUSE_LEFT) {
                handle_mouse_click(ev.x, ev.y);
                win = &windows[active_win];
            }
            draw_editor();
            continue;
        }

        if (ev.type == TB_EVENT_KEY) {
            if (ev.key == 0 && ev.ch == 0) {
                draw_editor();
                continue;
            }

            if (menu_active) {
                if (ev.key == TB_KEY_ESC) {
                    menu_active = 0;
                    themes_expanded = 0;
                } else if (ev.ch == '1') {
                    current_theme_idx = 0;
                    save_config();
                } else if (ev.ch == '2') {
                    current_theme_idx = 1;
                    save_config();
                } else if (ev.ch == '3') {
                    current_theme_idx = 2;
                    save_config();
                }
                draw_editor();
                continue;
            }

            if (ev.key == TB_KEY_CTRL_S) {
                intentional_save_press = 1;
                if (!save_pending) {
                    save_pending = 1; 
                } else {
                    save_file(win);   
                    save_pending = 0; 
                }
                draw_editor();
                continue;
            }

            if (!intentional_save_press) save_pending = 0;

            if (ev.mod & TB_MOD_ALT) {
                if (ev.key == TB_KEY_TAB) {
                    if (total_windows > 1) {
                        active_win = (active_win + 1) % total_windows;
                        win = &windows[active_win];
                    }
                    draw_editor();
                    continue;
                }
                if (ev.ch == 't' || ev.ch == 'T') {
                    prompt_open_file();
                    win = &windows[active_win];
                    draw_editor();
                    continue;
                }
            }

            if (ev.key == TB_KEY_ESC) {
                struct tb_event next_ev;
                int peek_res = tb_peek_event(&next_ev, 50);
                if (peek_res > 0 && next_ev.type == TB_EVENT_KEY) {
                    if (next_ev.ch == 't' || next_ev.ch == 'T') {
                        tb_poll_event(&next_ev);
                        prompt_open_file();
                        win = &windows[active_win];
                        draw_editor();
                        continue;
                    }
                    if (next_ev.key == TB_KEY_TAB) {
                        tb_poll_event(&next_ev);
                        if (total_windows > 1) {
                            active_win = (active_win + 1) % total_windows;
                            win = &windows[active_win];
                        }
                        draw_editor();
                        continue;
                    }
                } else {
                    current_mode = MODE_NORMAL;
                    update_target_visual_x(win);
                    draw_editor();
                    continue;
                }
            }

            if (ev.key == TB_KEY_CTRL_Q) {
                if (process_exit_checks()) {
                    editor_running = 0;
                }
                draw_editor();
                continue;
            }

            if (ev.key == TB_KEY_ARROW_UP) {
                cursor_up(win);
                draw_editor(); continue;
            }
            if (ev.key == TB_KEY_ARROW_DOWN) {
                cursor_down(win);
                draw_editor(); continue;
            }
            if (ev.key == TB_KEY_ARROW_LEFT) {
                cursor_left(win);
                draw_editor(); continue;
            }
            if (ev.key == TB_KEY_ARROW_RIGHT) {
                cursor_right(win);
                draw_editor(); continue;
            }

            if (current_mode == MODE_NORMAL) {
                if (ev.ch == 'i' || ev.ch == 'I') {
                    current_mode = MODE_INSERT;
                    update_target_visual_x(win);
                    draw_editor();
                    continue;
                }
                if (ev.ch == 'm' || ev.ch == 'M') {
                    menu_active = 1;
                    draw_editor();
                    continue;
                }
                if (ev.ch == 't' || ev.ch == 'T') {
                    prompt_open_file();
                    win = &windows[active_win];
                    draw_editor();
                    continue;
                }
                if (ev.ch == 'h' || ev.ch == 'H') {
                    cursor_left(win);
                }
                else if (ev.ch == 'l' || ev.ch == 'L') {
                    cursor_right(win);
                }
                else if (ev.ch == 'k' || ev.ch == 'K') {
                    cursor_up(win);
                }
                else if (ev.ch == 'j' || ev.ch == 'J') {
                    cursor_down(win);
                }
                else if (ev.ch == '0') {
                    win->cursor_x = 0;
                    update_target_visual_x(win);
                }
                else if (ev.ch == '$') {
                    win->cursor_x = win->line_lengths[win->cursor_y];
                    update_target_visual_x(win);
                }
                else if (ev.ch == 'x' || ev.ch == 'X') {
                    if (win->cursor_x < win->line_lengths[win->cursor_y]) {
                        uint32_t dummy;
                        int char_len = safe_tb_utf8_char_to_unicode(&dummy, &win->buffer[win->cursor_y][win->cursor_x], win->line_lengths[win->cursor_y] - win->cursor_x);
                        if (char_len <= 0) char_len = 1;
                        for (int i = win->cursor_x; i < win->line_lengths[win->cursor_y] - char_len; i++) {
                            win->buffer[win->cursor_y][i] = win->buffer[win->cursor_y][i + char_len];
                        }
                        win->line_lengths[win->cursor_y] -= char_len;
                        win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                        win->is_dirty = 1;
                        update_target_visual_x(win);
                    }
                }
                draw_editor();
                continue; 
            }

            else if (current_mode == MODE_INSERT) {
                if (ev.key == TB_KEY_TAB) {
                    if ((win->line_lengths[win->cursor_y] + TAB_SPACES) < MAX_COLS - 1) {
                        for (int i = win->line_lengths[win->cursor_y]; i >= win->cursor_x; i--) {
                            win->buffer[win->cursor_y][i + TAB_SPACES] = win->buffer[win->cursor_y][i];
                        }
                        for (int s = 0; s < TAB_SPACES; s++) {
                            win->buffer[win->cursor_y][win->cursor_x + s] = ' ';
                        }
                        win->line_lengths[win->cursor_y] += TAB_SPACES;
                        win->cursor_x += TAB_SPACES;
                        win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                        win->is_dirty = 1;
                        update_target_visual_x(win);
                    }
                    draw_editor();
                    continue;
                }

                if (ev.key == TB_KEY_ENTER) {
                    if (win->cursor_y < MAX_LINES - 1) {
                        int split_idx = win->cursor_x;
                        
                        if (split_idx > 0 && split_idx < win->line_lengths[win->cursor_y] &&
                            win->buffer[win->cursor_y][split_idx - 1] == '{' && win->buffer[win->cursor_y][split_idx] == '}') {
                            
                            for (int i = win->max_line_used; i > win->cursor_y; i--) {
                                memcpy(win->buffer[i + 2], win->buffer[i], MAX_COLS);
                                win->line_lengths[i + 2] = win->line_lengths[i];
                            }
                            
                            int copy_len = win->line_lengths[win->cursor_y] - split_idx;
                            
                            memcpy(win->buffer[win->cursor_y + 2], &win->buffer[win->cursor_y][split_idx], copy_len);
                            win->line_lengths[win->cursor_y + 2] = copy_len;
                            win->buffer[win->cursor_y + 2][copy_len] = '\0';
                            
                            memset(win->buffer[win->cursor_y + 1], ' ', TAB_SPACES);
                            win->buffer[win->cursor_y + 1][TAB_SPACES] = '\0';
                            win->line_lengths[win->cursor_y + 1] = TAB_SPACES;
                            
                            win->line_lengths[win->cursor_y] = split_idx;
                            win->buffer[win->cursor_y][split_idx] = '\0';
                            
                            win->cursor_y++;
                            win->cursor_x = TAB_SPACES;
                            win->max_line_used += 2;
                            win->is_dirty = 1;
                        } else {
                            for (int i = win->max_line_used; i > win->cursor_y; i--) {
                                memcpy(win->buffer[i + 1], win->buffer[i], MAX_COLS);
                                win->line_lengths[i + 1] = win->line_lengths[i];
                            }
                            
                            int copy_len = win->line_lengths[win->cursor_y] - split_idx;
                            if (copy_len > 0) {
                                memcpy(win->buffer[win->cursor_y + 1], &win->buffer[win->cursor_y][split_idx], copy_len);
                                win->line_lengths[win->cursor_y + 1] = copy_len;
                                win->line_lengths[win->cursor_y] = split_idx;
                            } else {
                                win->line_lengths[win->cursor_y + 1] = 0;
                            }
                            win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                            win->buffer[win->cursor_y + 1][win->line_lengths[win->cursor_y + 1]] = '\0';
                            
                            win->cursor_y++;
                            win->cursor_x = 0;
                            win->max_line_used++;
                            win->is_dirty = 1;
                        }
                        update_target_visual_x(win);
                    }
                } 
                else if (ev.key == TB_KEY_BACKSPACE || ev.key == TB_KEY_BACKSPACE2) {
                    if (win->cursor_x > 0) {
                        int initial_x = win->cursor_x;
                        int prev_byte_pos = win->cursor_x - 1;
                        while (prev_byte_pos > 0 && ((win->buffer[win->cursor_y][prev_byte_pos] & 0xC0) == 0x80)) {
                            prev_byte_pos--;
                        }
                        
                        uint32_t dummy;
                        int char_len = safe_tb_utf8_char_to_unicode(&dummy, &win->buffer[win->cursor_y][prev_byte_pos], initial_x - prev_byte_pos);
                        if (prev_byte_pos + char_len != initial_x) {
                            prev_byte_pos = initial_x - 1;
                            char_len = 1;
                        }

                        for (int i = prev_byte_pos; i < win->line_lengths[win->cursor_y] - char_len; i++) {
                            win->buffer[win->cursor_y][i] = win->buffer[win->cursor_y][i + char_len];
                        }
                        win->line_lengths[win->cursor_y] -= char_len;
                        win->cursor_x = prev_byte_pos;
                        win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                        win->is_dirty = 1;
                        update_target_visual_x(win);
                    } else if (win->cursor_x == 0 && win->cursor_y > 0) {
                        int prev_line = win->cursor_y - 1;
                        int prev_len = win->line_lengths[prev_line];
                        
                        if (win->line_lengths[win->cursor_y] > 0) {
                            int chars_to_copy = win->line_lengths[win->cursor_y];
                            if (prev_len + chars_to_copy > MAX_COLS - 1) {
                                chars_to_copy = (MAX_COLS - 1) - prev_len;
                            }
                            memcpy(&win->buffer[prev_line][prev_len], &win->buffer[win->cursor_y][0], chars_to_copy);
                            win->line_lengths[prev_line] += chars_to_copy;
                        }
                        win->buffer[prev_line][win->line_lengths[prev_line]] = '\0';

                        for (int i = win->cursor_y; i < win->max_line_used; i++) {
                            memcpy(win->buffer[i], win->buffer[i + 1], MAX_COLS);
                            win->line_lengths[i] = win->line_lengths[i + 1];
                        }
                        
                        win->line_lengths[win->max_line_used] = 0;
                        if (win->max_line_used > 0) win->max_line_used--;
                        
                        win->cursor_y = prev_line;
                        win->cursor_x = prev_len;
                        win->is_dirty = 1;
                        update_target_visual_x(win);
                    }
                }
                else if (ev.ch != 0) {
                    char utf8_seq[8];
                    int char_len = tb_utf8_unicode_to_char(utf8_seq, ev.ch);
                    
                    if (char_len > 0 && (win->line_lengths[win->cursor_y] + char_len) < MAX_COLS - 1) {
                        for (int i = win->line_lengths[win->cursor_y]; i >= win->cursor_x; i--) {
                            win->buffer[win->cursor_y][i + char_len] = win->buffer[win->cursor_y][i];
                        }
                        memcpy(&win->buffer[win->cursor_y][win->cursor_x], utf8_seq, char_len);
                        win->line_lengths[win->cursor_y] += char_len;
                        
                        if (char_len == 1) {
                            char opened = utf8_seq[0];
                            char closed = 0;
                            if (opened == '{') closed = '}';
                            else if (opened == '(') closed = ')';
                            else if (opened == '[') closed = ']';
                            else if (opened == '"') closed = '"';
                            else if (opened == '\'') closed = '\'';
                            
                            if (closed != 0 && (win->line_lengths[win->cursor_y] + 1) < MAX_COLS - 1) {
                                int insertion_point = win->cursor_x + 1;
                                for (int i = win->line_lengths[win->cursor_y]; i >= insertion_point; i--) {
                                    win->buffer[win->cursor_y][i + 1] = win->buffer[win->cursor_y][i];
                                }
                                win->buffer[win->cursor_y][insertion_point] = closed;
                                win->line_lengths[win->cursor_y]++;
                                win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                            }
                        }
                        
                        win->cursor_x += char_len;
                        win->buffer[win->cursor_y][win->line_lengths[win->cursor_y]] = '\0';
                        win->is_dirty = 1;
                        update_target_visual_x(win);
                    }
                }
            }
        }
        draw_editor();
    }

    tb_shutdown();
    return 0;
}