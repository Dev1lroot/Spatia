// SPDX-License-Identifier: AGPL-3.0-or-later
//! One of Spatia's browser screens, its page drawn by Raccoon: a program of its own, started by the game for each
//! screen (src/client/browser_raccoon.cpp), so that a page can neither stall the game nor take it down.
//!
//! It calls the game back on the loopback (the port it is given) and says the token it was given (the environment's
//! SPATIA_SCREEN_TOKEN) first. Then both ways: u8 what, u32 how many bytes (little-endian), the bytes.
//!   from the game  N an address   C a click (f32 x, y)   W the wheel (f32 x, y, dy)   K a key (WebDriver's)
//!   to the game    F a picture (u32 width, height, RGBA rows from the top)   U where the page is   E a text field has
//!                  the keyboard (u8)   S what is wrong ("" nothing)
//! The connection gone, it ends.

use std::collections::HashMap;
use std::io::{Read, Write};
use std::net::TcpStream;
use std::sync::mpsc::{channel, Receiver, RecvTimeoutError, Sender};
use std::sync::Arc;
use std::time::{Duration, Instant};

use raccoon_app::content::{Cmd, ContentHandle, Mods, Update};
use raccoon_app::loader::{LoadEvent, Loader};
use raccoon_app::settings::Settings;
use raccoon_engine::scroll::ScrollRegion;
use raccoon_engine::{Color, DisplayList, FontContext, Rect};
use raccoon_gfx::soft::SoftRenderer;
use raccoon_gfx::{Placement, Renderer, RgbaImage, SceneBuilder};
use raccoon_net::Url;

const FRAME: Duration = Duration::from_millis(33);
const MAX_IN: usize = 1 << 20;

enum Ev {
    Load(LoadEvent),
    Up(Update),
    Game(u8, Vec<u8>),
    Quit,
}

fn read_game(mut s: TcpStream, tx: Sender<Ev>) {
    loop {
        let mut head = [0u8; 5];
        if s.read_exact(&mut head).is_err() {
            break;
        }
        let n = u32::from_le_bytes([head[1], head[2], head[3], head[4]]) as usize;
        if n > MAX_IN {
            break;
        }
        let mut body = vec![0u8; n];
        if s.read_exact(&mut body).is_err() || tx.send(Ev::Game(head[0], body)).is_err() {
            break;
        }
    }
    let _ = tx.send(Ev::Quit);
}

fn floats<const N: usize>(b: &[u8]) -> Option<[f32; N]> {
    let mut out = [0f32; N];
    for (i, o) in out.iter_mut().enumerate() {
        *o = f32::from_le_bytes(b.get(i * 4..i * 4 + 4)?.try_into().ok()?);
        if !o.is_finite() {
            return None;
        }
    }
    Some(out)
}

/// WebDriver's special keys (as the game sends Firefox) as a KeyboardEvent has them: key, code, what it types.
fn key(k: &str) -> Option<(String, String, Option<String>)> {
    let c = k.chars().next()?;
    let named = |n: &str| Some((n.to_owned(), n.to_owned(), None));
    match c {
        '\u{e003}' => named("Backspace"),
        '\u{e004}' => named("Tab"),
        '\u{e006}' | '\u{e007}' => Some(("Enter".into(), "Enter".into(), Some("\n".into()))),
        '\u{e00c}' => named("Escape"),
        '\u{e00e}' => named("PageUp"),
        '\u{e00f}' => named("PageDown"),
        '\u{e010}' => named("End"),
        '\u{e011}' => named("Home"),
        '\u{e012}' => named("ArrowLeft"),
        '\u{e013}' => named("ArrowUp"),
        '\u{e014}' => named("ArrowRight"),
        '\u{e015}' => named("ArrowDown"),
        '\u{e017}' => named("Delete"),
        '\u{e000}'..='\u{e0ff}' => None,
        ' ' => Some((" ".into(), "Space".into(), Some(" ".into()))),
        _ => {
            let code = match c {
                'a'..='z' | 'A'..='Z' => format!("Key{}", c.to_ascii_uppercase()),
                '0'..='9' => format!("Digit{c}"),
                _ => String::new(),
            };
            Some((k.to_owned(), code, Some(k.to_owned())))
        }
    }
}

struct Screen {
    out: TcpStream,
    content: ContentHandle,
    w: u32,
    h: u32,
    nav: u64,
    history: Vec<Url>,
    at: usize,
    list: Option<Arc<DisplayList>>,
    page_height: f32,
    scroll: f32,
    scrollers: Vec<ScrollRegion>,
    images: HashMap<String, Arc<RgbaImage>>,
    dirty: bool,
}

impl Screen {
    fn say(&mut self, what: u8, parts: &[&[u8]]) -> bool {
        let n: usize = parts.iter().map(|p| p.len()).sum();
        let mut head = vec![what];
        head.extend_from_slice(&(n as u32).to_le_bytes());
        self.out.write_all(&head).is_ok() && parts.iter().all(|p| self.out.write_all(p).is_ok())
    }

    fn load(&mut self, url: Url, referrer: Option<Url>, post: Option<raccoon_app::content::FormBody>) {
        self.nav += 1;
        self.images.clear();
        self.scrollers.clear();
        self.scroll = 0.0;
        self.content.send(Cmd::Navigate { nav: self.nav, url, referrer, post });
    }

    /// Somewhere new: what was ahead in the history is gone.
    fn go(&mut self, url: Url, replace: bool, referrer: Option<Url>, post: Option<raccoon_app::content::FormBody>) {
        if !matches!(url.scheme(), "http" | "https" | "about" | "data" | "blob") {
            return; // (never this computer's files)
        }
        self.remember(url.clone(), replace);
        self.load(url, referrer, post);
    }

    fn remember(&mut self, url: Url, replace: bool) {
        if self.history.is_empty() {
            self.history.push(url);
        } else if replace {
            self.history[self.at] = url;
        } else {
            self.history.truncate(self.at + 1);
            self.history.push(url);
            self.at += 1;
        }
    }

    fn game(&mut self, what: u8, body: &[u8]) {
        match what {
            b'N' => {
                if let Ok(url) = Url::parse(&String::from_utf8_lossy(body)) {
                    self.go(url, false, None, None);
                }
            }
            b'C' => {
                if let Some([x, y]) = floats(body) {
                    let mods = Mods::default;
                    self.content.send(Cmd::PointerMove { x, y });
                    self.content.send(Cmd::MouseDown { x, y, button: 0, mods: mods() });
                    self.content.send(Cmd::Click { x, y, button: 0, mods: mods() });
                }
            }
            b'W' => {
                if let Some([x, y, dy]) = floats(body) {
                    self.wheel(x, y, dy);
                }
            }
            b'K' => {
                if let Some((key, code, text)) = key(&String::from_utf8_lossy(body)) {
                    self.content.send(Cmd::Key { key, code, mods: Mods::default(), text });
                }
            }
            _ => {}
        }
    }

    /// The innermost box under the pointer that can still scroll takes the wheel, or else the page.
    fn wheel(&mut self, x: f32, y: f32, dy: f32) {
        self.content.send(Cmd::PointerMove { x, y });
        let scroll = self.scroll;
        if let Some(r) = self.scrollers.iter_mut().rev().find(|r| r.rect.contains(x, if r.fixed { y } else { y + scroll }) && r.can_scroll(0.0, dy)) {
            let to = (r.y + dy).clamp(0.0, r.max_y);
            self.content.send(Cmd::ScrollBox { node: r.node.0 as i64, dx: 0.0, dy: to - r.y });
            r.y = to;
            return;
        }
        let to = (scroll + dy).clamp(0.0, (self.page_height - self.h as f32).max(0.0));
        if to != scroll {
            self.scroll = to;
            self.dirty = true;
            self.content.send(Cmd::Scroll(to));
        }
    }

    fn update(&mut self, u: Update) {
        match u {
            Update::Frame { nav, list, height } if nav == self.nav => {
                self.list = Some(list);
                self.page_height = height;
                self.dirty = true;
            }
            Update::MediaFrame { nav, key, image } if nav == self.nav => {
                self.images.insert(key.to_string(), image);
                self.dirty = true;
            }
            Update::Committed { nav, url, .. } if nav == self.nav => {
                self.say(b'U', &[url.as_str().as_bytes()]);
                self.remember(url, true);
            }
            Update::Navigate { url, replace, referrer, post, .. } => self.go(url, replace, referrer, post),
            Update::PushUrl { url, replace, .. } => {
                self.say(b'U', &[url.as_str().as_bytes()]);
                self.remember(url, replace);
            }
            Update::HistoryGo(by) => {
                let to = self.at as i64 + by as i64;
                if by != 0 && to >= 0 && (to as usize) < self.history.len() {
                    self.at = to as usize;
                    self.load(self.history[self.at].clone(), None, None);
                }
            }
            // (nothing a page asks for, its sound aside, is given: no camera, no place, no messages)
            Update::Tell(raccoon_app::permissions::Tell::Ask(a)) => a.answer(false),
            Update::Editing(e) => {
                self.say(b'E', &[&[e as u8]]);
            }
            Update::Scrollers(r) => self.scrollers = r,
            Update::ScrollTo(y) => {
                self.scroll = y.clamp(0.0, (self.page_height - self.h as f32).max(0.0));
                self.dirty = true;
            }
            // (no drop-down to show here: each press goes to the next option)
            Update::SelectPopup { node, items, selected, .. } if !items.is_empty() => {
                self.content.send(Cmd::SelectChoose { node, option: selected.map_or(0, |i| (i + 1) % items.len()), toggle: false });
            }
            _ => {}
        }
    }

    fn draw(&self, fonts: &mut FontContext, scene: &mut SceneBuilder, soft: &mut SoftRenderer) -> bool {
        let Some(list) = &self.list else { return false };
        fonts.sync();
        let bg = list.background;
        let clear = if list.clear || bg.a < 255 { Color { r: 255, g: 255, b: 255, a: 255 } } else { bg };
        for _ in 0..5 {
            scene.begin(self.w, self.h, clear);
            let place = Placement { origin: (0.0, 0.0), clip: Rect::new(0.0, 0.0, self.w as f32, self.h as f32), scroll_y: self.scroll, scale: 1.0 };
            scene.draw_list(&list.items, place, fonts, &self.images);
            if !scene.overflowed() {
                break;
            }
            scene.atlas.clear();
        }
        soft.render(&scene.frame, &mut scene.atlas).is_ok()
    }
}

fn run(out: TcpStream, tx: Sender<Ev>, rx: Receiver<Ev>, w: u32, h: u32) {
    // (never the player's own Raccoon's settings or profile: a screen keeps nothing)
    let mut settings = Settings::default();
    settings.freeze_background_tabs = false;
    settings.save_form_data = false;
    settings.keep_site_data = false;
    settings.webgl = false;
    settings.apply_global();
    let t = tx.clone();
    let loader = Arc::new(Loader::new(6, Arc::new(move |e| {
        let _ = t.send(Ev::Load(e));
    })));
    let content = ContentHandle::spawn(1, loader, settings, Arc::new(move |_, u| {
        let _ = tx.send(Ev::Up(u));
    }), true, false);
    content.send(Cmd::Viewport { w: w as f32, h: h as f32 });
    let mut s = Screen { out, content, w, h, nav: 0, history: Vec::new(), at: 0, list: None, page_height: 0.0, scroll: 0.0, scrollers: Vec::new(), images: HashMap::new(), dirty: false };
    s.say(b'S', &[]);
    let mut fonts = FontContext::new();
    let mut scene = SceneBuilder::new();
    let mut soft = SoftRenderer::new(w, h);
    let mut last = Instant::now() - FRAME;
    loop {
        // everything that has come, then (30 times a second at most) one picture of it
        let wait = if s.dirty { FRAME.saturating_sub(last.elapsed()) } else { Duration::from_millis(250) };
        let mut next = match rx.recv_timeout(wait) {
            Ok(e) => Some(e),
            Err(RecvTimeoutError::Timeout) => None,
            Err(RecvTimeoutError::Disconnected) => return,
        };
        while let Some(ev) = next {
            match ev {
                Ev::Quit => return,
                Ev::Load(ev) => {
                    if let LoadEvent::Image { id, url, image: Some(img), .. } = &ev {
                        if id.nav == s.nav {
                            s.images.insert(url.to_string(), img.clone());
                            s.dirty = true;
                        }
                    }
                    s.content.send(Cmd::Load(ev));
                }
                Ev::Up(u) => s.update(u),
                Ev::Game(what, body) => s.game(what, &body),
            }
            next = rx.try_recv().ok();
        }
        if s.dirty && last.elapsed() >= FRAME {
            s.dirty = false;
            last = Instant::now();
            if s.draw(&mut fonts, &mut scene, &mut soft) {
                let (pw, ph) = (w.to_le_bytes(), h.to_le_bytes());
                if !s.say(b'F', &[&pw, &ph, &soft.pixels]) {
                    return;
                }
            }
        }
    }
}

fn main() {
    let args: Vec<u32> = std::env::args().skip(1).filter_map(|a| a.parse().ok()).collect();
    let (Some(&port), Some(&w), Some(&h), Ok(token)) = (args.first(), args.get(1), args.get(2), std::env::var("SPATIA_SCREEN_TOKEN")) else {
        eprintln!("spatia-raccoon: one of Spatia's browser screens; the game starts it itself");
        std::process::exit(2);
    };
    let Ok(mut s) = TcpStream::connect(("127.0.0.1", port as u16)) else { std::process::exit(1) };
    let _ = s.set_nodelay(true);
    if s.write_all(token.as_bytes()).is_err() {
        std::process::exit(1);
    }
    let (tx, rx) = channel();
    let (reader, t) = (s.try_clone().expect("the connection, twice"), tx.clone());
    std::thread::spawn(move || read_game(reader, t));
    run(s, tx, rx, w.clamp(16, 4096), h.clamp(16, 4096));
    std::process::exit(0); // (a page's threads don't hold it up)
}
