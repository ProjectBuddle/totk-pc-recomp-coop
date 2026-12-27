// TASK-152: the co-op line's texts (moved out of ui_text.c): the character row (ui/coop_menu.cpp) and char_model.c's
// restart note, in every language that has them. ui_text.c reads them through coop_ui_text where its own catalog has no
// entry (line_hooks.h; runtime/coop_off.c answers NULL without the line); the ids stay in ui_text.h. A missing entry
// falls back to English, as in ui_text.c.
#include <stddef.h>
#include <string.h>

#include "line_hooks.h"
#include "ui_text.h"

// English
static const char *const coop_en[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Character",
    [UI_MENU_COOP_CHARACTER_DESC] = "Who you play as. The game draws the character in Link's place, with your weapons, armour bonuses and moves working as usual (she keeps her own outfit). A new choice applies when you restart the game. In a co-op game the other players see you as her too.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Zelda (royal dress)",
    [UI_MENU_COOP_CUTSCENE_SYNC] = "Co-op cutscene sync & protection",
    [UI_MENU_COOP_CUTSCENE_SYNC_DESC] = "Protects players from enemy/duel damage during cutscenes and lets everyone watching the same pre-rendered video skip it together.",
    [UI_MENU_COOP_CUTSCENE_SKIP] = "Co-op cutscene skip policy",
    [UI_MENU_COOP_CUTSCENE_SKIP_DESC] = "How a pre-rendered video is skipped when several players watch the same one: Vote needs everyone watching to press +, Host lets the session's host skip, Anyone skips at once for everybody. Cutscenes the game draws itself are never voted on.",
    [UI_MENU_COOP_CUTSCENE_SKIP_VOTE] = "Vote (all ready)",
    [UI_MENU_COOP_CUTSCENE_SKIP_HOST] = "Host only",
    [UI_MENU_COOP_CUTSCENE_SKIP_ANYONE] = "Anyone",
    [UI_MENU_COOP_MENU_TIMEOUT] = "Close idle menus after (seconds)",
    [UI_MENU_COOP_MENU_TIMEOUT_DESC] = "The world goes on behind menus in co-op. A menu, map, quick menu or item popup you leave open closes by itself after this many seconds without input. 0 leaves menus open.",
    [UI_MENU_COOP_PIP] = "Show other players' videos",
    [UI_MENU_COOP_PIP_DESC] = "When another player watches a pre-rendered video, it plays small and silent in the corner. If your game starts the same video, the little window grows into it.",
    [UI_MENU_COOP_DIALOGUE] = "Show nearby dialogue",
    [UI_MENU_COOP_DIALOGUE_DESC] = "When a character talks to another player close to you, their words float over the character's head. They are in the language that player's game speaks. Off also keeps your own conversations to yourself.",
    [UI_MENU_COOP_BATTERY_MODE] = "Co-op Zonai battery mode",
    [UI_MENU_COOP_BATTERY_MODE_DESC] = "Per-player: each player's battery powers only the devices they activate. Shared pool: everyone shares one synchronized party Energy Gauge managed by the session host/reference.",
    [UI_MENU_COOP_BATTERY_PLAYER] = "Per-player",
    [UI_MENU_COOP_BATTERY_SHARED] = "Shared party pool",
    [UI_MENU_COOP_ULTRAHAND_FX] = "Other players' Ultrahand effects",
    [UI_MENU_COOP_ULTRAHAND_FX_DESC] = "Shows another player's Ultrahand the way they see it: the strand from their hand, the green outline, stripes and footprint of what they hold, and the glue to a part near it. The red mist on the ground stays with the player who uses Ultrahand.",
    [UI_MENU_COOP_ULTRAHAND_BEAM] = "Co-op Ultrahand tether",
    [UI_MENU_COOP_ULTRAHAND_BEAM_DESC] = "Draws a simple glowing green line to what another player holds where the game's own effects are not shown: with the setting above off, with Autobuild, or while the player's figure is not here.",
    [UI_COOP_VIDEO_VOTES] = "Skip video: %d/%d ready",
    [UI_COOP_VIDEO_VOTE] = "press + to vote",
    [UI_COOP_VIDEO_UNVOTE] = "voted, press + to take it back",
    [UI_COOP_VIDEO_HOST] = "press + to skip it for everyone",
    [UI_COOP_VIDEO_WAIT_HOST] = "the host decides, press + to ask",
    [UI_COOP_VIDEO_ANYONE] = "press + to skip it for everyone",
    [UI_COOP_SCENE_REMOTE] = "Player %d is in a story cutscene",
    [UI_COOP_WATCHING] = "Watching cutscene",
    [UI_COOP_HELD] = "Another player is holding that",
    [UI_COOP_TALKING] = "talking...",
    [UI_CHAR_RESTART] = "Your character changes when you restart the game",
};

// Russian
static const char *const coop_ru[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Персонаж",
    [UI_MENU_COOP_CHARACTER_DESC] = "За кого вы играете. Игра рисует персонажа на месте Линка; оружие, бонусы брони и движения работают как обычно (персонаж остаётся в своей одежде). Новый выбор вступает в силу после перезапуска игры. В совместной игре другие игроки тоже видят вас этим персонажем.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Зельда (королевское платье)",
    [UI_MENU_COOP_CUTSCENE_SKIP] = "Пропуск видеороликов в совместной игре",
    [UI_MENU_COOP_CUTSCENE_SKIP_DESC] = "Как пропускается готовый видеоролик, если его смотрят несколько игроков: голосование — все зрители должны нажать +, хост — пропускает хозяин сессии, любой — ролик сразу пропускается для всех. Сцены, которые игра рисует сама, на голосование не ставятся.",
    [UI_MENU_COOP_CUTSCENE_SKIP_VOTE] = "Голосование (все готовы)",
    [UI_MENU_COOP_CUTSCENE_SKIP_HOST] = "Только хост",
    [UI_MENU_COOP_CUTSCENE_SKIP_ANYONE] = "Любой игрок",
    [UI_MENU_COOP_MENU_TIMEOUT] = "Закрывать забытые меню через (секунд)",
    [UI_MENU_COOP_MENU_TIMEOUT_DESC] = "В совместной игре мир не останавливается, пока открыто меню. Меню, карта, быстрый выбор или окно предмета закрываются сами, если столько секунд ничего не нажимать. 0 — не закрывать.",
    [UI_MENU_COOP_PIP] = "Показывать видео других игроков",
    [UI_MENU_COOP_PIP_DESC] = "Когда другой игрок смотрит готовый видеоролик, он идёт в углу экрана в маленьком окне без звука. Если тот же ролик начнётся у вас, окно вырастет в него.",
    [UI_MENU_COOP_DIALOGUE] = "Показывать разговоры рядом",
    [UI_MENU_COOP_DIALOGUE_DESC] = "Когда персонаж говорит с другим игроком недалеко от вас, его слова видны над его головой на языке игры того игрока. Если выключить, другие не увидят и ваши разговоры.",
    [UI_COOP_VIDEO_VOTES] = "Пропуск ролика: готовы %d/%d",
    [UI_COOP_VIDEO_VOTE] = "нажмите +, чтобы проголосовать",
    [UI_COOP_VIDEO_UNVOTE] = "вы за, нажмите +, чтобы отменить",
    [UI_COOP_VIDEO_HOST] = "нажмите +, чтобы пропустить для всех",
    [UI_COOP_VIDEO_WAIT_HOST] = "решает хост, нажмите +, чтобы попросить",
    [UI_COOP_VIDEO_ANYONE] = "нажмите +, чтобы пропустить для всех",
    [UI_COOP_SCENE_REMOTE] = "Игрок %d смотрит сюжетную сцену",
    [UI_COOP_WATCHING] = "Смотрит ролик",
    [UI_COOP_HELD] = "Этот предмет держит другой игрок",
    [UI_COOP_TALKING] = "разговаривает...",
    [UI_CHAR_RESTART] = "Персонаж сменится после перезапуска игры",
};

// Simplified Chinese
static const char *const coop_zh_hans[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "角色",
    [UI_MENU_COOP_CHARACTER_DESC] = "你所扮演的角色。游戏会在林克的位置绘制该角色，武器、防具效果和动作照常生效（角色保留自己的服装）。新的选择在重新启动游戏后生效。联机游戏中其他玩家也会看到你是这个角色。",
    [UI_MENU_COOP_CHARACTER_DRESS] = "塞尔达（皇室礼服）",
    [UI_MENU_COOP_CUTSCENE_SKIP] = "联机视频跳过方式",
    [UI_MENU_COOP_CUTSCENE_SKIP_DESC] = "多名玩家观看同一段预渲染视频时如何跳过：投票需要所有观看者按下 +，房主由房主决定，任何人则立即为所有人跳过。由游戏实时绘制的过场动画不参与投票。",
    [UI_MENU_COOP_CUTSCENE_SKIP_VOTE] = "投票（全员同意）",
    [UI_MENU_COOP_CUTSCENE_SKIP_HOST] = "仅房主",
    [UI_MENU_COOP_CUTSCENE_SKIP_ANYONE] = "任何人",
    [UI_MENU_COOP_MENU_TIMEOUT] = "闲置菜单自动关闭（秒）",
    [UI_MENU_COOP_MENU_TIMEOUT_DESC] = "联机时打开菜单，世界不会暂停。菜单、地图、快捷栏或物品弹窗在这么多秒没有操作后会自动关闭。0 表示不关闭。",
    [UI_MENU_COOP_PIP] = "显示其他玩家的视频",
    [UI_MENU_COOP_PIP_DESC] = "其他玩家观看预渲染视频时，会在画面角落以静音小窗播放。如果你的游戏也开始播放同一段视频，小窗会放大并融入其中。",
    [UI_MENU_COOP_DIALOGUE] = "显示附近的对话",
    [UI_MENU_COOP_DIALOGUE_DESC] = "附近的角色与其他玩家交谈时，其话语会浮现在角色头顶，语言与该玩家的游戏相同。关闭后，你自己的对话也不会让他人看到。",
    [UI_COOP_VIDEO_VOTES] = "跳过视频：%d/%d 已同意",
    [UI_COOP_VIDEO_VOTE] = "按 + 投票",
    [UI_COOP_VIDEO_UNVOTE] = "已投票，按 + 取消",
    [UI_COOP_VIDEO_HOST] = "按 + 为所有人跳过",
    [UI_COOP_VIDEO_WAIT_HOST] = "由房主决定，按 + 请求跳过",
    [UI_COOP_VIDEO_ANYONE] = "按 + 为所有人跳过",
    [UI_COOP_SCENE_REMOTE] = "玩家 %d 正在观看剧情动画",
    [UI_COOP_WATCHING] = "正在观看过场动画",
    [UI_COOP_HELD] = "其他玩家正拿着它",
    [UI_COOP_TALKING] = "正在交谈……",
    [UI_CHAR_RESTART] = "重新启动游戏后更换角色",
};

// Brazilian Portuguese
static const char *const coop_pt_br[UI_TEXT_COUNT] = {
    [UI_MENU_COOP_CHARACTER] = "Personagem",
    [UI_MENU_COOP_CHARACTER_DESC] = "Com quem você joga. O jogo desenha o personagem no lugar do Link, com suas armas, bônus de armadura e movimentos funcionando normalmente (o personagem mantém a própria roupa). Uma nova escolha vale quando você reiniciar o jogo. Num jogo cooperativo os outros jogadores também veem você assim.",
    [UI_MENU_COOP_CHARACTER_DRESS] = "Zelda (vestido real)",
    [UI_MENU_COOP_CUTSCENE_SKIP] = "Pular vídeos no modo cooperativo",
    [UI_MENU_COOP_CUTSCENE_SKIP_DESC] = "Como um vídeo pré-renderizado é pulado quando vários jogadores veem o mesmo: Votação exige que todos os que assistem apertem +, Anfitrião deixa a decisão com o anfitrião da sessão, Qualquer um pula na hora para todos. Cenas desenhadas pelo próprio jogo nunca vão a votação.",
    [UI_MENU_COOP_CUTSCENE_SKIP_VOTE] = "Votação (todos prontos)",
    [UI_MENU_COOP_CUTSCENE_SKIP_HOST] = "Só o anfitrião",
    [UI_MENU_COOP_CUTSCENE_SKIP_ANYONE] = "Qualquer um",
    [UI_MENU_COOP_MENU_TIMEOUT] = "Fechar menus parados após (segundos)",
    [UI_MENU_COOP_MENU_TIMEOUT_DESC] = "No modo cooperativo o mundo continua atrás dos menus. Um menu, mapa, menu rápido ou aviso de item fecha sozinho após esses segundos sem nenhum comando. 0 mantém os menus abertos.",
    [UI_MENU_COOP_PIP] = "Mostrar vídeos de outros jogadores",
    [UI_MENU_COOP_PIP_DESC] = "Quando outro jogador vê um vídeo pré-renderizado, ele passa pequeno e sem som no canto da tela. Se o seu jogo iniciar o mesmo vídeo, a janelinha cresce até ele.",
    [UI_MENU_COOP_DIALOGUE] = "Mostrar conversas próximas",
    [UI_MENU_COOP_DIALOGUE_DESC] = "Quando um personagem fala com outro jogador perto de você, as palavras aparecem sobre a cabeça dele, no idioma do jogo daquele jogador. Desligado, suas próprias conversas também não são mostradas.",
    [UI_COOP_VIDEO_VOTES] = "Pular vídeo: %d/%d prontos",
    [UI_COOP_VIDEO_VOTE] = "aperte + para votar",
    [UI_COOP_VIDEO_UNVOTE] = "você votou, aperte + para desfazer",
    [UI_COOP_VIDEO_HOST] = "aperte + para pular para todos",
    [UI_COOP_VIDEO_WAIT_HOST] = "o anfitrião decide, aperte + para pedir",
    [UI_COOP_VIDEO_ANYONE] = "aperte + para pular para todos",
    [UI_COOP_SCENE_REMOTE] = "O jogador %d está em uma cena da história",
    [UI_COOP_WATCHING] = "Vendo uma cena",
    [UI_COOP_HELD] = "Outro jogador está segurando isso",
    [UI_COOP_TALKING] = "conversando...",
    [UI_CHAR_RESTART] = "Seu personagem muda quando você reiniciar o jogo",
};

static const struct { const char *lang; const char *const *text; } coop_rows[] = {
    {"en", coop_en}, {"ru", coop_ru}, {"zh-Hans", coop_zh_hans}, {"pt-BR", coop_pt_br},
};

const char *coop_ui_text(const char *lang, UiTextId id) {
    for (size_t i = 0; i < sizeof coop_rows / sizeof *coop_rows; i++)
        if (!strcmp(coop_rows[i].lang, lang)) return coop_rows[i].text[id];
    return NULL;
}
