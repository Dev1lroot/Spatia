#pragma once
// The UI: every menu is a floating window. Each window is drawn into a picture of its own (its own framebuffer), the
// same way in both modes: on the desktop the pictures are laid over the screen (dragged by their title bar), in VR
// they hang in the room before you, each a panel of its own, and a controller's ray is its mouse (the trigger clicks).
//
// Immediate mode: each frame a window says what is in it, top down, and is told what was done with it:
//   if (ui.button("Host")) ...;  ui.slider("Volume", v, 0, 2);  ui.field("name", text);
// Text comes from a TrueType font (assets/fonts: Lato) by stb_truetype, its glyphs packed into one texture at the start.
#include "engine/gl.hpp"
#include <functional>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spatia {

struct Rgba {
    float r = 1, g = 1, b = 1, a = 1;
};

namespace theme {
inline constexpr Rgba window{0.09f, 0.10f, 0.13f, 1.0f}, title{0.13f, 0.15f, 0.20f, 1}, text{0.92f, 0.94f, 0.98f, 1},
    dim{0.58f, 0.62f, 0.70f, 1}, accent{0.25f, 0.55f, 0.95f, 1}, button{0.18f, 0.20f, 0.26f, 1}, hover{0.25f, 0.28f, 0.36f, 1},
    field{0.05f, 0.06f, 0.08f, 1}, bad{0.95f, 0.35f, 0.32f, 1}, ok{0.35f, 0.85f, 0.5f, 1}, line{0.24f, 0.27f, 0.34f, 1};
inline constexpr float corner = 6;   // (buttons' corners: slightly rounded, pixels)
}

class Font {
public:
    bool load(const std::string& ttf, float pixelHeight);
    float width(const std::string& s) const;
    float height() const { return size_; }
    float ascent() const { return ascent_; }
    GLuint texture() const { return tex_; }
    struct Quad { float x0, y0, x1, y1, u0, v0, u1, v1; };
    // the glyph quads for text with its pen at (x, y: the top of the line); returns the pen's x after
    float layout(const std::string& s, float x, float y, std::vector<Quad>& out) const;

private:
    struct Glyph { float x0, y0, x1, y1, u0, v0, u1, v1, advance; };
    std::map<uint32_t, Glyph> glyphs_;
    GLuint tex_ = 0;
    float size_ = 16, ascent_ = 12;
};

// draws rectangles, text and pictures in pixels (0, 0 at the top left) into what is bound, w x h
class Painter {
public:
    bool init(const std::string& assetsDir);
    void begin(int w, int h);
    void rect(float x, float y, float w, float h, Rgba c);
    void frame(float x, float y, float w, float h, Rgba c, float t = 1);
    // rounded: what is drawn next is clipped to this rectangle with rounded corners (ring > 0: only an outline that
    // thick inside its edge), smoothly, till unrounded()
    void rounded(float x, float y, float w, float h, float radius, float ring = 0);
    void unrounded();
    void roundRect(float x, float y, float w, float h, Rgba c, float radius);
    void roundFrame(float x, float y, float w, float h, Rgba c, float t, float radius);
    void triangle(float x0, float y0, float x1, float y1, float x2, float y2, Rgba c);   // (filled: a 3D shape's faces)
    void text(float x, float y, const std::string& s, Rgba c = theme::text);
    void image(float x, float y, float w, float h, GLuint tex, bool flipY = false, float radius = 0);   // (radius: its corners rounded)
    void clip(float x, float y, float w, float h);   // (within the clip already set: clips nest)
    void unclip();                                     // back to the clip before
    void end();
    const Font& font() const { return font_; }
    float lineH() const { return font_.height() + 6; }

private:
    void flush();
    struct V { float x, y, u, v, r, g, b, a, useTex; };
    std::vector<V> verts_;
    GLuint prog_ = 0, vao_ = 0, vbo_ = 0, white_ = 0, boundTex_ = 0;
    int w_ = 0, h_ = 0;
    Font font_;
    std::vector<std::array<float, 4>> clips_;
    void applyClip();
};

// the mouse (or a controller's ray) over a window this frame, in its pixels
struct UiInput {
    float x = -1, y = -1;
    bool over = false;          // the pointer is on this window
    bool down = false, pressed = false, released = false;
    float wheel = 0;
    std::string typed;          // characters typed this frame (UTF-8)
    bool backspace = false, enter = false, tab = false, escape = false;
    double time = 0;
};

class Window {
public:
    Window(std::string id, std::string title, float w, float h);
    ~Window();
    std::string id, title;
    float w, h;                 // its size in pixels (its picture's)
    float x = 60, y = 60;       // desktop: where it is on the screen
    // VR: where it hangs in the room (its middle), how it is turned (a quaternion x, y, z, w: its face +z; any way at
    // all, as the hand that held it turned it), and how wide it is (metres: its pixels / 900, times vrScale)
    float vrPos[3] = {0, 1.4f, -1.2f};
    float vrRot[4] = {0, 0, 0, 1};
    float vrWidth = 0.9f, vrScale = 1;
    // VR: windows opened from one another hang in one place, a pile (0: none): the newest (the highest order) in front, the
    // others behind it by `back` steps (gliding there: a spring, backV its speed). shown: how far it has opened (0 to 1),
    // out of the spot pressed for it (fromX, fromY: metres from its middle)
    int pile = 0, order = 0;
    float back = 0, backV = 0, shown = 0, fromX = 0, fromY = 0;
    bool open = true, placed = false, closable = true, resizable = true;
    bool frameless = false;     // no title bar, no frame, see-through: an overlay (the characters' screen)
    bool tool = false;          // a tool's (the editor's): open beside the game, the mouse still looks; closeAll leaves it
    float userW = 0, userH = 0;   // the size its player dragged it to (0: as it asks)
    GLuint texture() const { return tex_; }
    // the picture made again for this frame: bound for drawing into, w x h
    void bind();
    void unbind(int screenW, int screenH);

private:
    GLuint fbo_ = 0, tex_ = 0;
    int tw_ = 0, th_ = 0;
};

// little pictures drawn with squares (any font has them): on icon buttons and in grid cells
enum class Icon { None, Plus, Pen, Left, Right, Mirror, Browser, Globe, Import, Trash, Export, Person, Box, Play, Folder, Link, Gear, Power,
                  Back, Face, People, Shield, Chat, Speaker, Screen, Shapes, Sparkle,
                  // the poses (a figure from the side): standing, the built-in ones in their order (model.hpp builtinPoses)
                  Stand, Crouch, Sit, SitFloor, LieUp, LieDown, Crawl,
                  // faces (an emotion's tile, by its name: emotionIcon), a switch (a toggle's), a camera, a photo
                  FaceSad, FaceAngry, FaceSurprised, FaceWink, FaceTongue, FaceCalm, Switch, Camera, Photo,
                  Circle, Polygon, Magnet, Mop, Door, Home };
// a face for an emotion, by what its name says ("Happy", "sad", "Blep" ...): Face where nothing fits
Icon emotionIcon(const std::string& name);
// a built-in pose's figure (posture 1 .. builtinPoses().size()); 0: standing
Icon poseIcon(int posture);

// a grid's cell: its picture (a texture: a preview; else its icon), its name, a line under it
struct Cell {
    std::string label, sub;
    Icon icon = Icon::None;
    bool dim = false;
};

// widgets, laid out top down in the window being drawn
class Gui {
public:
    Gui(Painter& p) : p_(p) {}
    // begins a window's frame (its title bar, close box); false when it isn't open
    void begin(Window& win, const UiInput& in);
    void end();
    bool closeClicked() const { return closeClicked_; }
    // a window held by its title bar or by its content (where no widget is), or by its edges and corners to size it
    enum Edge { Left = 1, Right = 2, Top = 4, Bottom = 8 };
    bool dragging(const std::string& id) const { return dragWin_ == id; }
    int resizing(const std::string& id) const { return sizeWin_ == id ? sizeEdges_ : 0; }
    bool holding() const { return !dragWin_.empty() || !sizeWin_.empty(); }
    static constexpr float EDGE = 8;   // (how near an edge sizes it, pixels)
    static constexpr float SCROLLBAR = 24;   // (the room kept on the right for the scrollbar, the edge beside it)
    float titleH() const;

    void heading(const std::string& s);
    void label(const std::string& s, Rgba c = theme::text);
    void note(const std::string& s, Rgba c = theme::dim);   // (wraps)
    // a progress bar, the column's width: done 0 .. 1; < 0 how far isn't known (a piece of it sweeps across)
    void progress(float done, float height = 12);
    void plate(float x, float y, float w, float h, Rgba c);   // a rounded panel behind what is put on it next (an overlay's)
    void backdrop(Rgba c);   // the whole window filled (an overlay's background)
    bool button(const std::string& s, bool enabled = true, Rgba face = theme::button);
    // a big button (the menus'): easy to see, easy to hit with a ray; its label and, under it, what it does
    bool bigButton(const std::string& s, const std::string& what = "", bool enabled = true, Rgba face = theme::button);
    bool check(const std::string& s, bool& v);
    bool slider(const std::string& s, float& v, float lo, float hi, const char* fmt = "%.2f");
    bool field(const std::string& id, std::string& text, bool password = false, const std::string& hint = "");
    bool number(const std::string& id, double& v, double lo, double hi, int decimals = 0);   // a field that takes a number
    int list(const std::string& id, const std::vector<std::string>& rows, int selected, int visibleRows = 6);   // clicked row, else -1
    // a level meter (dB, -70 .. 0), a mark on it (a threshold: dragged, when given)
    bool meter(const std::string& s, float db, float* mark = nullptr, Rgba c = theme::ok);
    // the spectrum (dB by band, log-spaced lo..hi Hz) with an equaliser over it: n points at hz[], each dragged up and down
    // (gain dB in eq[], -12 .. +12)
    bool equaliser(const std::string& id, const std::vector<float>& bandsDb, float lo, float hi, float* eq, const float* hz, int n, float height = 160);
    // a button with an icon (and a label under or beside it), w x h (0: the column's width, a line's height)
    bool iconButton(Icon icon, const std::string& label = "", float w = 0, float h = 0, bool enabled = true, Rgba face = theme::button);
    void icon(Icon i, float x, float y, float size, Rgba c);   // (drawn where it is said: in the window's pixels)
    void centered(const std::string& s, Rgba c = theme::text, Rgba back = {0, 0, 0, 0});
    // a picture (top row first), as wide as the column and as tall as its shape says, maxH at most (narrower then)
    void picture(GLuint tex, float aspect, float maxH, bool flipY = false);   // a line in the column's middle (on back)
    // a pad (a 2D puppet): dragged within it, x and y -1 .. 1 (up +); its four ways' names at its sides
    bool pad(const std::string& id, float& x, float& y, const std::string labels[4], float size = 220);
    // one of several: < its name >, stepping through them (wrapping round)
    bool stepper(const std::string& label, const std::vector<std::string>& options, int& value);
    // one of several, chosen from a list that drops down under it (open: the caller's, whether it is down): true when
    // another was chosen
    bool combo(const std::string& id, const std::vector<std::string>& options, int& value, bool& open);
    // big tiles: an icon with a short label under it, as many across as fit; the clicked one, else -1
    // (on: shown lit, a switch that is on)
    struct Tile {
        Icon icon;
        std::string label;
        bool on = false, enabled = true;
        Rgba face = theme::button;
        GLuint tex = 0;   // a picture in place of its icon (an avatar's own: avatar.json "icon"), top row first
    };
    int tiles(const std::vector<Tile>& t, float tileW = 150, float tileH = 130);
    // a grid of cells, as many across as fit cellW: the clicked one, else -1. tex(i): its picture (0: none yet), asked
    // only for the cells that show
    int grid(const std::string& id, int count, int selected, float cellW, float cellH, const std::function<Cell(int)>& cell,
             const std::function<GLuint(int)>& tex);
    // the next widgets at (x, y) in the window, w wide (absolute: an overlay's layout); flow() back to top down
    void at(float x, float y, float w);
    void flow();
    float cursorY() const { return y_; }
    float cursorX() const { return cx(); }   // (where the next widget's column starts: drawing beside it)
    void reserveRight(float w) { reserve_ = w; }   // the next bigButton keeps its text out of w pixels at its right
    void separator();
    void space(float h = 6);
    void row(int columns);      // the next widgets side by side, `columns` of them in equal parts
    void endRow();
    float width() const { return colW_; }
    bool anyFocus() const { return !focus_.empty(); }
    const std::string& focusKey() const { return focus_; }   // ("window id/field id": the field typed into, "" none)
    int focusPresses() const { return focusPresses_; }       // (fields clicked so far: each click one more)
    // a keyboard's key, at (x, y) below the title bar (not scrolled), w x h: true when pressed (and, repeat, again and
    // again while held). lit: shown as on (Shift, Caps)
    bool keyCap(const std::string& id, float x, float y, float w, float h, const std::string& label, bool lit = false, bool repeat = false);
    void unfocus() { focus_.clear(); }
    void focus(const std::string& key) { focus_ = key, ++focusPresses_; }   // ("window id/field id")

private:
    bool hit(float x, float y, float w, float h) const;
    void advance(float h);
    float cx() const;
    Painter& p_;
    UiInput in_;
    Window* win_ = nullptr;
    float y_ = 0, pad_ = 10, reserve_ = 0;
    int cols_ = 0, col_ = 0;
    float colW_ = 0, rowH_ = 0, rowY_ = 0, atX_ = -1, flowY_ = 0, rowWhole_ = 0;
    void stroke(float x0, float y0, float x1, float y1, float t, Rgba c);
    bool closeClicked_ = false;
    std::string dragWin_, sizeWin_;
    int sizeEdges_ = 0;
    mutable bool pressTaken_ = false;   // (a widget took this frame's press: it isn't a drag)
    std::string focus_;         // the field being typed into ("" none)
    int focusPresses_ = 0;
    std::string keyHeld_;       // (a key held: since when, and when it last repeated)
    double keyHeldAt_ = 0, keyRepeatAt_ = 0;
    std::map<std::string, float> scroll_;
    std::string held_;          // a slider held
    // the window's own scrolling: its content below the title bar, a scrollbar when it doesn't fit
    float top_ = 0, scrollY_ = 0;
    bool wheelUsed_ = false, sbHeld_ = false;
    float sbGrab_ = 0;
    std::string sbWin_;
};

} // namespace spatia
