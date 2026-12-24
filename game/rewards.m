/* Rayman 3's trophies: the list, what earns them and the player's setting.  The rest is the kit's (runtime/trophies). */
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "win.h"
#include "trophies.h"

extern void audio_chime(void);

/* Titles have a capital only where a sentence would, in all languages (the owner's choice).
   One line per trophy: English, French, Portuguese.  "worldN" is earned by reaching world N, "finished" at the story's end. */
static const PkTrophy trophies[] = {
  {"world1", PK_BRONZE, 0, {"A fresh start", "Nouveau départ", "Um novo começo"},
   {"The Fairy Council gives the adventure its first spark.", "Le Concile des Fées donne le premier élan de l'aventure.",
    "O Conselho das Fadas dá o primeiro impulso à aventura."}},
  {"world2", PK_BRONZE, 0, {"Into the woods", "En plein bois", "Mata adentro"},
   {"Clearleaf Forest: the trail begins under the leaves.", "La Forêt de Claire-Feuille : le sentier commence sous les feuilles.",
    "A Floresta das Folhas Claras: a trilha começa sob as folhas."}},
  {"world3", PK_BRONZE, 0, {"Murk and mire", "Marais et mystères", "Lama e mistério"},
   {"The Bog of Murk: muddy boots ahead.", "Les Marais Crapoteux : attention aux bottes crottées.",
    "O Pântano Sombrio: botas enlameadas pela frente."}},
  {"world4", PK_BRONZE, 0, {"Rest in pieces", "Repos éternel", "Descanse em pedaços"},
   {"The Land of the Livid Dead: a lively detour.", "La Lande aux Esprits Frappés : un détour plein de vie.",
    "A Terra dos Mortos Lívidos: um desvio cheio de vida."}},
  {"world5", PK_SILVER, 0, {"Sand and secrets", "Sable et secrets", "Areia e segredos"},
   {"The Desert of the Knaaren: hot sand, cool nerves.", "Le Désert des Knaarens : sable chaud, nerfs solides.",
    "O Deserto dos Knaaren: areia quente, sangue frio."}},
  {"world6", PK_SILVER, 0, {"The long way", "Le grand détour", "O caminho mais longo"},
   {"The Longest Shortcut: the shortcut was not that short.", "Le Grand Raccourci : le raccourci n'était pas si court.",
    "O Atalho Mais Longo: o atalho não era tão curto assim."}},
  {"world7", PK_SILVER, 0, {"Cloud nine", "La tête dans les nuages", "Nas nuvens"},
   {"The Summit Beyond the Clouds: a well-earned view.", "Le Sommet d'Outre-Nuées : une vue bien méritée.",
    "O Cume Além das Nuvens: uma vista merecida."}},
  {"world8", PK_SILVER, 0, {"Hoodlum hideout", "Repaire des Hoodlums", "Esconderijo dos Hoodlums"},
   {"Hoodlum Headquarters: you found their hideout.", "Le Quartier Général Hoodlums : tu as trouvé leur repaire.",
    "O Quartel-General dos Hoodlums: você achou o esconderijo deles."}},
  {"world9", PK_SILVER, 1, {"Top of the heap", "Au sommet", "No topo"},
   {"The Tower of the Leptys: the view is worth the climb.", "La Tour du Leptys : la vue vaut la montée.",
    "A Torre do Leptys: a vista vale a subida."}},
  {"finished", PK_GOLD, 1, {"The end?", "La fin ?", "Fim?"},
   {"The story is over. For now.", "L'histoire est finie. Pour l'instant.",
    "A história acabou. Por enquanto."}},
};

static char level_file[256];        /* the last level the game opened */

static int test_conditions(void) {
  const char *h = getenv("PK_HIDDEN");
  return pk_app_mode && h && strcmp(h, "0") && getenv("PK_TROPHY_TEST");
}
static const char *base_name(const char *path) {
  const char *b = path;
  for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
  return b;
}
/* sea_10 opens world 7: so says the exe's own table of first levels, at 0x5bee94. */
static int world_of_level(const char *base) {
  static const struct { const char *prefix; int world; } t[] = {
    {"intro_", 1}, {"wood_", 2}, {"swamp_", 3}, {"moor_", 4}, {"knaar_", 5},
    {"flash_", 6}, {"sea_", 7}, {"mount_", 7}, {"fact_", 8}, {"tower_", 9}, {"lept_", 9}, {0, 0}
  };
  for (int i = 0; t[i].prefix; i++) if (!strncasecmp(base, t[i].prefix, strlen(t[i].prefix))) return t[i].world;
  return 0;
}
void game_trophies_level(const char *path) {
  if (!path) return;
  snprintf(level_file, sizeof level_file, "%s", path);
  if (!pk_app_mode) return;
  pk_trophies_quiet(1);
  pk_trophies_note("level %s", base_name(path));
  if (getenv("PK_LEVEL") && !test_conditions()) return;
  const char *base = base_name(path);
  /* After the last level comes the credits level. Leaving the last level for the menu opens menumap first, so the menu's credits do not count. */
  static int in_last;
  if (in_last && !strcasecmp(base, "staff.lvl")) pk_trophies_earn("finished");
  in_last = !strcasecmp(base, "lept_15.lvl");
  int world = world_of_level(base);
  for (int w = 1; w <= world; w++) {
    char id[16]; snprintf(id, sizeof id, "world%d", w);
    pk_trophies_earn(id);
  }
}
void game_trophies_video(const char *name) {
  if (!pk_app_mode || !name) return;
  pk_trophies_quiet(1);
  pk_trophies_note("video %s level %s", base_name(name), level_file);
  if (getenv("PK_LEVEL") && !test_conditions()) return;
  if (strcasecmp(base_name(name), "outro.bik")) return;
  /* The story ends in lept_15; the menu's Album can play the same video at another level. */
  if (strcasecmp(base_name(level_file), "lept_15.lvl")) return;
  pk_trophies_earn("finished");
}
void game_trophies_context(int context) {
  if (!pk_app_mode) return;
  static int last = -1;
  if (context != last) { last = context; pk_trophies_note("context %d pic %u", context, (unsigned)(pk_clock_pictures() + 1)); }
  pk_trophies_quiet(context != 0);
}
void game_trophies_settings_changed(void) {
  pk_trophies_show(pk_ini_int("C:\\Rayman3\\display.ini", "Display", "TrophyNotifications", 1) != 0);
}
/* Test-only: feed level names through the same condition function, without the game's start-up. */
static void test_levels_hook(void) {
  const char *list = getenv("PK_TROPHY_TEST_LEVELS");
  if (!list || !*list || !test_conditions()) return;
  char copy[4096]; snprintf(copy, sizeof copy, "%s", list);
  char *save = 0;
  for (char *name = strtok_r(copy, ",", &save); name; name = strtok_r(0, ",", &save)) {
    char path[512]; size_t n = strlen(name);
    if (n >= 4 && !strcasecmp(name + n - 4, ".bik")) { game_trophies_video(name); continue; }
    if (n >= 4 && !strcasecmp(name + n - 4, ".lvl")) snprintf(path, sizeof path, "%s", name);
    else snprintf(path, sizeof path, "%s.lvl", name);
    game_trophies_level(path);
  }
  level_file[0] = 0;
}
void game_trophies_start(void) {
  if (!pk_app_mode) return;
  static int started;
  if (started) return;
  started = 1;
  pk_trophies_chime = audio_chime;
  pk_trophies_start(trophies, (int)(sizeof trophies / sizeof trophies[0]));
  pk_trophies_quiet(1);          /* nothing shows before the game says that it is in play */
  game_trophies_settings_changed();
  @autoreleasepool { test_levels_hook(); }
}
