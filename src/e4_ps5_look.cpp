// What the player sees as PlayStation: "PlayStation 5" in the texts, PlayStation button pictures, and the
// port's own credits.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include <sys/mman.h>

#include <rex/logging/log_category.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/ppc/hook.h>

#include "e4_online.h"
#include "generated/default/e4_funcs.h"

// art/make-art.py makes this file.
__asm__(".section .rodata\n.global e4_art\n.global e4_art_end\n.hidden e4_art\n.hidden e4_art_end\n"
        "e4_art:\n.incbin \"" E4_ART "\"\ne4_art_end:\n.previous\n");
extern "C" const unsigned char e4_art[], e4_art_end[];

#ifndef E4_SERVER_NAME
#define E4_SERVER_NAME "the online service"  // from .env, see .env.example
#endif

namespace {

/** What the server is called: as built, or as told together with another server. */
std::u16string ServerName() {
  const char* const server = std::getenv("E4_SERVER");
  const char* const name = std::getenv("E4_SERVER_TITLE");
  std::u16string out;
  for (const char* c = name ? name : ""; *c && out.size() < 40; ++c) {
    if (*c >= 32 && *c < 127) out += static_cast<char16_t>(*c);
  }
  if (!out.empty()) return out;
  return server && *server ? u"the online service" : u"" E4_SERVER_NAME;
}

u32 Load32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }
void Store32(u8* p, u32 v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<u8>(v >> (24 - i * 8));
}
float LoadF(const u8* p) {
  const u32 v = Load32(p);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(u8* p, float f) {
  u32 v;
  std::memcpy(&v, &f, 4);
  Store32(p, v);
}

/** Where a guest address is on the host. From 0xE0000000 up the PS5 has everything 4 KB further on. */
u8* At(u8* base, u32 address) { return base + address + rex::memory::detail::PhysicalHostOffset(address); }

char16_t Char(const u8* p) { return static_cast<char16_t>(p[0] << 8 | p[1]); }

/** Makes part of the loaded image writable while it lives. */
class Writable {
 public:
  Writable(u8* first, u8* last, int after) : after_(after) {
    constexpr uintptr_t kPage = 0x4000;
    first_ = reinterpret_cast<uintptr_t>(first) & ~(kPage - 1);
    size_ = ((reinterpret_cast<uintptr_t>(last) + kPage - 1) & ~(kPage - 1)) - first_;
    good_ = mprotect(reinterpret_cast<void*>(first_), size_, PROT_READ | PROT_WRITE) == 0;
  }
  ~Writable() {
    if (good_ && after_ != (PROT_READ | PROT_WRITE)) mprotect(reinterpret_cast<void*>(first_), size_, after_);
  }
  explicit operator bool() const { return good_; }

 private:
  uintptr_t first_;
  size_t size_;
  int after_;
  bool good_;
};

// The game's texts, big endian UTF-16. A text is only changed when the longer one fits in the zeros behind it.
constexpr u32 kTexts = 0x820A0000, kTextsEnd = 0x8222C000;

std::u16string Replace(std::u16string text, std::u16string_view from, std::u16string_view to) {
  for (size_t at = 0; (at = text.find(from, at)) != std::u16string::npos; at += to.size()) {
    text.replace(at, from.size(), to);
  }
  return text;
}

void PatchTexts(u8* base) {
  u8* const first = base + kTexts;
  u8* const last = base + kTextsEnd;
  Writable writable(first, last, PROT_READ);
  if (!writable) {
    REXLOG_WARN("texts: cannot write");
    return;
  }
  int changed = 0, left = 0;
  for (u8* p = first; p + 8 < last; p += 2) {
    if (Char(p) != u'X' || Char(p + 2) != u'b' || Char(p + 4) != u'o' || Char(p + 6) != u'x') continue;
    u8* start = p;
    while (start - 2 >= first && Char(start - 2) != 0) start -= 2;
    std::u16string text;
    u8* q = start;
    for (; q < last && Char(q) != 0; q += 2) text += Char(q);
    size_t room = text.size();
    for (u8* z = q + 2; z < last && Char(z) == 0; z += 2) ++room;
    u8* const end = q;
    std::u16string changed_text;
    // "PS5" where the full name does not fit
    for (std::u16string_view name : {u"PlayStation 5", u"PS5"}) {
      changed_text = Replace(text, u"Xbox 360 Memory Unit", std::u16string(name) + u" storage");
      changed_text = Replace(Replace(changed_text, u"Xbox 360", name), u"Xbox360", name);
      if (changed_text.size() <= room) break;
    }
    // The server that stands in for it. The Arcade texts are changed below.
    if (text.find(u"Arcade") == std::u16string::npos && text.find(u"\u30A2\u30FC\u30B1") == std::u16string::npos) {
      const std::u16string named = Replace(Replace(changed_text, u"the Xbox LIVE", ServerName()), u"Xbox LIVE", ServerName());
      if (named.size() <= room) changed_text = named;
    }
    if (changed_text != text) {
      if (changed_text.size() <= room) {
        const size_t size = std::max(text.size(), changed_text.size());
        for (size_t i = 0; i < size; ++i) {
          const char16_t c = i < changed_text.size() ? changed_text[i] : u'\0';
          start[i * 2] = static_cast<u8>(c >> 8);
          start[i * 2 + 1] = static_cast<u8>(c);
        }
        ++changed;
      } else {
        ++left;
      }
    }
    p = end;
  }
  REXLOG_INFO("texts: {} no longer name the Xbox, {} did not fit", changed, left);
}

// Texts that no longer fit. Button names in brackets, like [A], are pictures.
struct Words {
  u32 address;
  std::u16string_view from, to;
};
constexpr Words kButtonWords[] = {
    {0x82106218, u"A Button", u"Cross Button"},
    {0x82107118, u"A Button", u"Cross Button"},
    {0x821CB2F0, u"R4 The Revenge (A Button Shot Control)", u"R4 The Revenge (Cross Button Shot Control)"},
    {0x82140270, u"Tap the A button to the beat. ", u"Tap the Cross button to the beat. "},
    {0x82225538, u"Push BACK button to return to title screen.", u"Push the touchpad to return to title."},
    {0x82225708, u"Push START to hide menu", u"OPTIONS to hide menu"},
    {0x822280C8, u"Push START button", u"Push OPTIONS"},
    {0x820EEFB8, u"Return To Arcade", u"Return To Home"},
    {0x820EF3B8, u"Return To Arcade", u"Return To Home"},
    {0x820F2C38, u"Return To Arcade", u"Return To Home"},
    {0x820F5638, u"Return To Arcade", u"Return To Home"},
    {0x820EF7B8, u"Retour vers Arcade", u"Retour à l'accueil"},
    {0x820F8038, u"Retour vers Arcade", u"Retour à l'accueil"},
    {0x820EFBB8, u"Torna ad Arcade", u"Torna alla Home"},
    {0x820FAA38, u"Torna ad Arcade", u"Torna alla Home"},
    {0x820EFFB8, u"Zurück zu Arcade", u"Zur Startseite"},
    {0x820FD438, u"Zurück zu Arcade", u"Zur Startseite"},
    {0x820F03B8, u"Volver a Arcade", u"Volver al inicio"},
    {0x820FFE38, u"Volver a Arcade", u"Volver al inicio"},
    {0x820F07B8, u"Voltar ao Arcade", u"Voltar ao início"},
    {0x82102838, u"Voltar ao Arcade", u"Voltar ao início"},
    {0x821C8FF0, u"Press [A] to exit to Xbox LIVE Arcade.  [B] Back", u"Press [A] to exit to the home screen.  [B] Back"},
    {0x821C95F0, u"Appuyer sur [A] pour quitter Xbox LIVE Arcade.  [B] Retour", u"Appuyer sur [A] pour quitter le jeu.  [B] Retour"},
    {0x821C98F0, u"Premi [A] per tornare a Xbox LIVE Arcade.  [B] Indietro", u"Premi [A] per tornare alla Home.  [B] Indietro"},
    {0x821C9BF0, u"Mit [A] zurück zu Xbox LIVE Arcade.  [B] Zurück", u"Mit [A] zur Startseite.  [B] Zurück"},
    {0x821C9EF0, u"Pulsa [A] para salir a Xbox LIVE Arcade.  [B] Atrás", u"Pulsa [A] para salir al inicio.  [B] Atrás"},
    {0x821CA1F0, u"Prime [A] para saíres para o Xbox LIVE Arcade.  [B] Retroceder", u"Prime [A] para saíres do jogo.  [B] Retroceder"},
    {0x82224648, u"Are you sure you want to exit to Xbox LIVE Arcade?", u"Are you sure you want to exit to the home screen?"},
    {0x82224720, u"Voulez-vous vraiment quitter et retourner vers Xbox LIVE Arcade ?", u"Voulez-vous vraiment quitter le jeu ?"},
    {0x822247C8, u"Sei sicuro di voler uscire da Xbox LIVE Arcade?", u"Sei sicuro di voler uscire dal gioco?"},
    {0x82224838, u"Wollen Sie wirklich zu Xbox LIVE Arcade wechseln?", u"Wollen Sie das Spiel wirklich beenden?"},
    {0x822248C0, u"¿Seguro que quieres salir de Xbox LIVE Arcade?", u"¿Seguro que quieres salir del juego?"},
    {0x82224940, u"Tens a certeza de que queres sair do Xbox LIVE Arcade?", u"Tens a certeza de que queres sair do jogo?"},
    // Xbox screens that do not exist here
    {0x821BC8F0, u"[Y] Gamer Card", u" "},
    {0x821BCFF0, u"[Y] Voir la carte du joueur", u" "},
    {0x821BD370, u"[Y] Vedi scheda giocatore", u" "},
    {0x821BD6F0, u"[Y] Spielerkarte ansehen", u" "},
    {0x821BDA70, u"[Y] Ver tarjeta de jugador", u" "},
    {0x821BDDF0, u"[Y] Ver o Cartão de Jogador", u" "},
    {0x8218C9F0, u"Use [RB] to view host's gamercard.", u" "},
    {0x8218F0F0, u"Appuyer sur [RB] pour afficher la carte du joueur du créateur.", u" "},
    {0x82190470, u"Usa [RB] per vedere la scheda giocatore dell'host.", u" "},
    {0x821917F0, u"Mit [RB] Spielerkarte des Hosts ansehen.", u" "},
    {0x82192B70, u"Pulsa [RB] para ver la tarjeta del host", u" "},
    {0x82193EF0, u"Usa o [RB] para veres o gamercard do anfitrião. ", u" "},
    {0x82195FF0, u"Press [RB] to view challenger's gamer card.", u" "},
    {0x82197BF0, u"Appuyer sur [RB] pour afficher la carte de l'adversaire.", u" "},
    {0x821989F0, u"Premi [RB] per vedere la scheda giocatore dello sfidante.", u" "},
    {0x821997F0, u"Mit [RB] Spielerkarte des Herausforderers ansehen.", u" "},
    {0x8219A5F0, u"Pulsa [RB] para ver la tarjeta de jugador de tu adversario.", u" "},
    {0x8219B3F0, u"Prime [RB] para veres o gamercard do opositor.", u" "},
    {0x821A6C70, u"[X] View Opponent's gamer card", u" "},
    {0x821A7770, u"[X] Voir la carte du joueur de l'adversaire", u" "},
    {0x821A7CF0, u"[X] Vedi scheda giocatore dell'avversario", u" "},
    {0x821A8270, u"[X] Gegnerische Spielerkarte ansehen", u" "},
    {0x821A87F0, u"[X] Ver tarjeta de jugador del rival", u" "},
    {0x821A8D70, u"[X] Ver o gamercard do opositor.", u" "},
    {0x821A6CF0, u"[Y] Submit Review", u" "},
    {0x821A77F0, u"[Y] Envoyer évaluation", u" "},
    {0x821A7D70, u"[Y] Invia rapporto", u" "},
    {0x821A82F0, u"[Y] Beurteilung senden", u" "},
    {0x821A8870, u"[Y] Enviar informe", u" "},
    {0x821A8DF0, u"[Y] Submeter Opinião", u" "},
};

void PatchButtonWords(u8* base) {
  Writable writable(base + kTexts, base + kTextsEnd, PROT_READ);
  if (!writable) return;
  int changed = 0;
  for (const Words& words : kButtonWords) {
    u8* const p = base + words.address;
    const size_t size = std::max(words.from.size(), words.to.size());
    bool good = true;
    // The old text, then zeros for as far as the new one goes and one more
    for (size_t i = 0; i <= size; ++i) good &= Char(p + i * 2) == (i < words.from.size() ? words.from[i] : u'\0');
    if (!good) continue;
    for (size_t i = 0; i < size; ++i) {
      const char16_t c = i < words.to.size() ? words.to[i] : u'\0';
      p[i * 2] = static_cast<u8>(c >> 8);
      p[i * 2 + 1] = static_cast<u8>(c);
    }
    ++changed;
  }
  REXLOG_INFO("texts: {} of {} other texts changed", changed, std::size(kButtonWords));
}

// Texts with a button's letter in quotes, and the name that goes there: 'A' or 'B'.
struct QuotedButton {
  u32 address;
  std::u16string_view name;
};
constexpr QuotedButton kQuotedButtons[] = {
    {0x821D8170, u"Cross"},
    {0x821DA170, u"Croix"},
    {0x821DB170, u"Croce"},
    {0x821DC170, u"Kreuz"},
    {0x821DD170, u"Cruz"},
    {0x821DE170, u"Cruz"},
    {0x821DEE70, u"Circle"},
    {0x821E0E70, u"Rond"},
    {0x821E1E70, u"Cerchio"},
    {0x821E2E70, u"Kreis"},
    {0x821E3E70, u"Círculo"},
    {0x821E4E70, u"Círculo"},
    {0x821F3C70, u"Cross"},
    {0x821F5C70, u"Croix"},
    {0x821F6C70, u"Croce"},
    {0x821F7C70, u"Kreuz"},
    {0x821F8C70, u"Cruz"},
    {0x821F9C70, u"Cruz"},
    {0x82210830, u"Circle"},
    {0x82212830, u"Rond"},
    {0x82213830, u"Cerchio"},
    {0x82214830, u"Kreis"},
    {0x82215830, u"Círculo"},
    {0x82216830, u"Círculo"},
    {0x822249EC, u"X"},
    {0x82224A18, u"X"},
    {0x82224A58, u"X"},
    {0x82224A8C, u"X"},
    {0x82224AC4, u"X"},
    {0x82224AF8, u"X"},
};
void PatchQuotedButtons(u8* base) {
  for (const QuotedButton& button : kQuotedButtons) {
    std::u16string text;
    for (const u8* p = base + button.address; text.size() < 128 && Char(p); p += 2) text += Char(p);
    size_t at = text.find(u"'A'");
    if (at == std::u16string::npos) at = text.find(u"'B'");
    if (at == std::u16string::npos) continue;
    E4SetText(base, button.address, text.replace(at + 1, 1, button.name));
  }
}

// S4's help page told how to record from the Xbox's music player. Eight lines from the third on, 0x100 apart.
// The third of them and the last are headlines.
struct HelpPage {
  u32 address;
  std::u16string_view lines[8];
};
constexpr HelpPage kMusicHelp[] = {
    {0x82201B70,
     {u"To begin, copy your songs into the 'music' folder next to eboot.bin.",
      u"(MP3, FLAC or WAV files. FTP or a USB drive will do.)",
      u"Your Own Songs in S4 Mode",
      u"The game finds the beat of each song by itself.",
      u"If it gets one wrong, put the tempo in its name: 'My Song 128bpm.mp3'.",
      u"Moving through the list plays each song.",
      u"Songs longer than 5:14 fade out there.",
      u"Now choose 'Play Wiz Ur Muzik' in the S4 menu!"}},
    {0x82203B70,
     {u"Copiez d'abord vos morceaux dans le dossier 'music', à côté d'eboot.bin.",
      u"(Fichiers MP3, FLAC ou WAV, par FTP ou clé USB.)",
      u"Vos propres morceaux en mode S4",
      u"Le jeu trouve lui-même le rythme de chaque morceau.",
      u"S'il se trompe, ajoutez le tempo au nom : 'Mon titre 128bpm.mp3'.",
      u"Parcourez la liste pour écouter chaque morceau.",
      u"Au-delà de 5:14, le morceau s'arrête en fondu.",
      u"Choisissez 'Jouez avec notre musique' dans le menu S4 !"}},
    {0x82204B70,
     {u"Per iniziare, copia i brani nella cartella 'music' accanto a eboot.bin.",
      u"(File MP3, FLAC o WAV, via FTP o chiavetta USB.)",
      u"I tuoi brani in modalità S4",
      u"Il gioco trova da solo il ritmo di ogni brano.",
      u"Se sbaglia, scrivi il tempo nel nome: 'Mio brano 128bpm.mp3'.",
      u"Scorri la lista per ascoltare ogni brano.",
      u"I brani più lunghi di 5:14 sfumano in quel punto.",
      u"Ora scegli 'Gioca Con la Tua Musica' nel menu S4!"}},
    {0x82205B70,
     {u"Kopieren Sie zuerst Ihre Songs in den Ordner 'music' neben eboot.bin.",
      u"(MP3, FLAC oder WAV, per FTP oder USB-Stick.)",
      u"Eigene Songs im S4-Modus",
      u"Das Spiel findet den Takt jedes Songs von selbst.",
      u"Stimmt er nicht, hilft das Tempo im Namen: 'Mein Song 128bpm.mp3'.",
      u"Beim Blättern in der Liste wird jeder Song gespielt.",
      u"Songs über 5:14 werden dort ausgeblendet.",
      u"Wählen Sie nun 'Spiel mit unserer Musik' im S4-Menü!"}},
    {0x82206B70,
     {u"Primero copia tus canciones en la carpeta 'music', junto a eboot.bin.",
      u"(Archivos MP3, FLAC o WAV, por FTP o memoria USB.)",
      u"Tus canciones en el modo S4",
      u"El juego encuentra solo el ritmo de cada canción.",
      u"Si se equivoca, pon el tempo en el nombre: 'Mi canción 128bpm.mp3'.",
      u"Recorre la lista para escuchar cada canción.",
      u"Las canciones de más de 5:14 se desvanecen ahí.",
      u"¡Ahora elige 'Juega con tu música' en el menú S4!"}},
    {0x82207B70,
     {u"Primeiro copia as tuas músicas para a pasta 'music', junto a eboot.bin.",
      u"(Ficheiros MP3, FLAC ou WAV, por FTP ou pen USB.)",
      u"As tuas músicas no Modo S4",
      u"O jogo encontra sozinho o ritmo de cada música.",
      u"Se errar, põe o tempo no nome: 'Minha faixa 128bpm.mp3'.",
      u"Percorre a lista para ouvir cada música.",
      u"As músicas com mais de 5:14 desvanecem aí.",
      u"Agora escolhe 'Jogar com a Tua Música' no menu S4!"}},
};
void PatchMusicHelp(u8* base) {
  for (const HelpPage& page : kMusicHelp) {
    for (u32 i = 0; i < std::size(page.lines); ++i) E4SetText(base, page.address + i * 0x100, page.lines[i]);
  }
}

// The credits: 122 lines of {position, hue, scale, font, text}. The original team's end at the line of dashes,
// and the Xbox LIVE Arcade team's begin behind it. Ours go between, so those behind move down.
struct Line {
  float y, hue, scale;
  int font;
  const char* text;
};
constexpr u32 kCredits = 0x8276B0F8, kCreditLines = 122, kDashes = 0x820A0424;
constexpr Line kOurs[] = {{0, 60, .6f, 0, "PlayStation 5 Version"},
                          {50, 180, .5f, 0, "Port Direction & Testing"},
                          {70, -1, .5f, 1, "zefie"},
                          {120, 180, .5f, 0, "Recompilation & Programming"},
                          {140, -1, .5f, 1, "Claude (Anthropic)"},
                          {190, 60, .5f, 1, "--------------------"}};
constexpr float kOurHeight = 315;
float g_ours_at = 0;  // 0: not in the credits

void MoveCredits(u8* base) {
  u8* const lines = base + kCredits;
  u32 dashes = 0;
  while (dashes < kCreditLines && Load32(lines + dashes * 20 + 16) != kDashes) ++dashes;
  if (dashes + 1 >= kCreditLines) {
    REXLOG_WARN("credits: not as expected, left alone");
    return;
  }
  Writable writable(lines, lines + kCreditLines * 20, PROT_READ | PROT_WRITE);
  if (!writable) return;
  g_ours_at = LoadF(lines + (dashes + 1) * 20);
  for (u32 i = dashes + 1; i < kCreditLines; ++i) StoreF(lines + i * 20, LoadF(lines + i * 20) + kOurHeight);
}

}  // namespace

/** Once, before the game starts. */
void E4LookStart(u8* base) {
  PatchTexts(base);
  PatchButtonWords(base);
  PatchMusicHelp(base);
  PatchQuotedButtons(base);
  // Ranked matches are not offered (e4_versus.cpp). Seven languages, each with five texts of which these are two.
  for (u32 language = 0; language < 7; ++language) {
    E4SetText(base, 0x8217FC70 + language * 0x500, u" ");
    E4SetText(base, 0x8217FE70 + language * 0x500, u" ");
  }
  MoveCredits(base);
  E4NetworkMenu(base);
}

REX_EXTERN(sub_823B56E0);  // Font::Begin
REX_EXTERN(sub_8233AA18);
REX_EXTERN(sub_82334ED8);  // a color from hue, saturation and alpha
REX_EXTERN(sub_823B5A20);  // Font::DrawText
REX_EXTERN(sub_8233A9B0);
REX_EXTERN(sub_823B6270);  // Font::End

// "Connecting to Xbox LIVE" has no room for a longer name where it is stored, but it is drawn from a copy that has.
static bool g_connecting = false;
REX_EXTERN(__imp__sub_822CD0B8);
REX_HOOK_RAW(sub_822CD0B8) {
  g_connecting = true;
  __imp__sub_822CD0B8(ctx, base);
  g_connecting = false;
}
REX_EXTERN(__imp__sub_823B5A20);
REX_HOOK_RAW(sub_823B5A20) {
  if (E4PresetText(ctx, base)) return;
  if (g_connecting && ctx.r7.u32) {
    u8* const p = base + ctx.r7.u32;
    std::u16string text;
    while (text.size() < 63 && Char(p + text.size() * 2)) text += Char(p + text.size() * 2);
    const std::u16string named = Replace(text, u"Xbox LIVE", ServerName());
    if (named != text && named.size() < 64) {
      for (size_t i = 0; i <= named.size(); ++i) {
        const char16_t c = i < named.size() ? named[i] : u'\0';
        p[i * 2] = static_cast<u8>(c >> 8);
        p[i * 2 + 1] = static_cast<u8>(c);
      }
    }
  }
  __imp__sub_823B5A20(ctx, base);
}

// The credits screen. Draws our lines the way the game's own loop draws each of its lines.
REX_EXTERN(__imp__sub_82290A50);
REX_HOOK_RAW(sub_82290A50) {
  const u32 device = ctx.r3.u32;
  __imp__sub_82290A50(ctx, base);
  if (g_ours_at == 0) return;
  const auto number = [&](u32 address) { return LoadF(base + address); };
  const float scroll = number(0x8284BB48), height = number(0x82232AF0), ramp_in = number(0x820EC824 + 48);
  const float ramp_out = number(0x82232778), slope = number(0x822322E0), top = number(0x82232D04);
  const float center = number(0x820EC824 + 7072), width = number(0x881E9F70), unit = number(0x82797DB8);
  const u32 stack = ctx.r1.u32;
  ctx.r1.u64 = stack - 512;
  Store32(base + stack - 512, stack);
  const u32 text = stack - 256;
  for (const Line& line : kOurs) {
    const float at = scroll - (g_ours_at + line.y);
    if (at < 0 || at > height) continue;
    float alpha = 1;
    if (at < ramp_in) alpha = at * slope;
    else if (at > ramp_out) alpha = (height - at) * slope;
    size_t n = 0;
    for (; line.text[n] && n < 60; ++n) {
      base[text + n * 2] = 0;
      base[text + n * 2 + 1] = static_cast<u8>(line.text[n]);
    }
    base[text + n * 2] = base[text + n * 2 + 1] = 0;
    const u32 font = line.font ? 0x827739F0 : 0x82773C18;
    ctx.r3.u64 = font;
    sub_823B56E0(ctx, base);
    ctx.r3.u64 = device;
    sub_8233AA18(ctx, base);
    StoreF(base + font + 40, line.scale * width);
    StoreF(base + font + 44, line.scale * unit);
    ctx.f1.f64 = std::max(line.hue, 0.f);
    ctx.f2.f64 = line.hue < 0 ? 0 : 1;
    ctx.f3.f64 = std::clamp(alpha, 0.f, 1.f);
    sub_82334ED8(ctx, base);
    ctx.r6.u64 = ctx.r3.u32;
    ctx.r3.u64 = font;
    ctx.r7.u64 = text;
    ctx.r8.u64 = 6;  // centered
    ctx.f1.f64 = width * center;
    ctx.f2.f64 = unit * (top - at);
    ctx.f3.f64 = 0;
    sub_823B5A20(ctx, base);
    ctx.r3.u64 = device;
    sub_8233A9B0(ctx, base);
    ctx.r3.u64 = font;
    sub_823B6270(ctx, base);
  }
  ctx.r1.u64 = stack;
}

namespace {

// Where a pixel of a tiled 32 bit texture is
u32 TiledOffset(u32 x, u32 y, u32 pitch) {
  const u32 macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << 9;
  const u32 micro = ((x & 7) + ((y & 6) << 2)) << 2;
  const u32 o = macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 8) << 5) + ((y & 1) << 4);
  return ((o & ~511u) << 3) + ((o & 448) << 2) + (o & 63) + ((y & 16) << 7) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6);
}

void PutArt(u8* base, const char* name, u32 texture) {
  for (const u8* p = e4_art; p + 40 <= e4_art_end;) {
    const u32 width = Load32(p + 32), height = Load32(p + 36);
    const u8* pixels = p + 40;
    if (std::strncmp(reinterpret_cast<const char*>(p), name, 32) == 0) {
      const u32 word0 = Load32(At(base, texture + 28)), word1 = Load32(At(base, texture + 32));
      const u32 word2 = Load32(At(base, texture + 36));
      const u32 pitch = ((word0 >> 22) & 0x1FF) * 32;
      if ((word1 & 63) != 6 || !(word0 >> 31) || (word2 & 0x1FFF) + 1 != width ||
          ((word2 >> 13) & 0x1FFF) + 1 != height) {
        REXLOG_WARN("art: {} is not as expected, left alone", name);
        return;
      }
      // Only this size: the smaller copies (mip levels) that come with it still hold the old picture.
      u8* const fetch = At(base, texture + 28);
      Store32(fetch + 16, Load32(fetch + 16) & ~0x3FCu);
      Store32(fetch + 20, Load32(fetch + 20) & 0xFFFu);
      u8* const out = At(base, word1 & 0xFFFFF000u);
      for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) std::memcpy(out + TiledOffset(x, y, pitch), pixels + (y * width + x) * 4, 4);
      }
      return;
    }
    p = pixels + width * height * 4;
  }
}

}  // namespace

REX_EXTERN(__imp__sub_823B6488);
REX_EXTERN(__imp__MmAllocatePhysicalMemoryEx);
REX_EXTERN(__imp__MmFreePhysicalMemory);

/** Makes a texture of the "zefie" picture, 0 if that fails. Its header is a copy of a button picture's. */
u32 E4StartScreen(PPCContext& ctx, u8* base, u32 resource) {
  constexpr u32 kSize = 1344, kBytes = kSize * kSize * 4, kHeader = 64;
  const u32 stack = ctx.r1.u32;
  ctx.r1.u64 = stack - 256;
  Store32(base + stack - 256, stack);
  std::memcpy(base + stack - 64, "XCAA.tga", 9);
  ctx.r3.u64 = resource;
  ctx.r4.u64 = stack - 64;
  __imp__sub_823B6488(ctx, base);
  const u32 model = ctx.r3.u32;
  u32 memory = 0;
  if (model && (Load32(At(base, model + 32)) & 63) == 6) {
    ctx.r3.u64 = 0;
    ctx.r4.u64 = kBytes + 4096;
    ctx.r5.u64 = 0x404;  // read and write, write combined
    ctx.r6.u64 = 0;
    ctx.r7.u64 = 0xFFFFFFFF;
    ctx.r8.u64 = 4096;
    __imp__MmAllocatePhysicalMemoryEx(ctx, base);
    memory = ctx.r3.u32;
  }
  ctx.r1.u64 = stack;
  if (!memory) {
    REXLOG_WARN("start screen: no texture");
    return 0;
  }
  const u32 texture = memory + kBytes;
  std::memcpy(At(base, texture), At(base, model), kHeader);
  u8* const fetch = At(base, texture + 28);
  Store32(fetch, (Load32(fetch) & ~(0x1FFu << 22)) | 0x80000000u | (kSize / 32) << 22);
  Store32(fetch + 4, (Load32(fetch + 4) & 0xFFFu) | memory);
  Store32(fetch + 8, (kSize - 1) | (kSize - 1) << 13);
  PutArt(base, "zefie", texture);
  return texture;
}

void E4StartScreenDone(PPCContext& ctx, u8* base, u32 texture) {
  ctx.r3.u64 = 0;
  ctx.r4.u64 = texture - 1344 * 1344 * 4;
  __imp__MmFreePhysicalMemory(ctx, base);
}

// Resource::GetTexture: r4 is the name. The game asks for each picture once, at startup.
REX_HOOK_RAW(sub_823B6488) {
  const u32 name = ctx.r4.u32;
  __imp__sub_823B6488(ctx, base);
  if (name && ctx.r3.u32) PutArt(base, reinterpret_cast<const char*>(base + name), ctx.r3.u32);
}

void E4SetWord(u8* base, u32 address, u32 value) {
  u8* const p = base + address;
  Writable writable(p, p + 4, PROT_READ);
  if (!writable) return;
  for (int i = 0; i < 4; ++i) p[i] = static_cast<u8>(value >> (24 - i * 8));
}

void E4SetText(u8* base, u32 address, std::u16string_view text) {
  u8* const p = base + address;
  Writable writable(p, p + (text.size() + 1) * 2, PROT_READ);
  if (!writable) return;
  for (size_t i = 0; i <= text.size(); ++i) {
    const char16_t c = i < text.size() ? text[i] : u'\0';
    p[i * 2] = static_cast<u8>(c >> 8);
    p[i * 2 + 1] = static_cast<u8>(c);
  }
}
