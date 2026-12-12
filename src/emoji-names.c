/* turbomost: the emoji by the names Mattermost gives them. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "emoji-names.h"

/* The usual reactions, with the other names Mattermost knows them by. Each is one character,
   with no selector of the emoji form (U+FE0F) and no joiner (U+200D): the width the screen gives
   such a sequence is not the one counted, and the row would shift. */
static const struct
{
    const char *name;
    const char *symbol;
} names[] = {
    { "+1", "👍" }, { "thumbsup", "👍" }, { "-1", "👎" }, { "thumbsdown", "👎" },
    { "smile", "😄" }, { "smiley", "😃" }, { "grinning", "😀" }, { "grin", "😁" },
    { "laughing", "😆" }, { "satisfied", "😆" }, { "sweat_smile", "😅" }, { "joy", "😂" },
    { "rofl", "🤣" }, { "rolling_on_the_floor_laughing", "🤣" }, { "slightly_smiling_face", "🙂" },
    { "upside_down_face", "🙃" }, { "wink", "😉" }, { "blush", "😊" }, { "innocent", "😇" },
    { "heart_eyes", "😍" }, { "star_struck", "🤩" }, { "star-struck", "🤩" }, { "kissing_closed_eyes", "😚" }, { "kissing_heart", "😘" }, { "yum", "😋" },
    { "stuck_out_tongue", "😛" }, { "stuck_out_tongue_winking_eye", "😜" }, { "zany_face", "🤪" },
    { "thinking_face", "🤔" }, { "thinking", "🤔" }, { "shushing_face", "🤫" },
    { "neutral_face", "😐" }, { "expressionless", "😑" }, { "no_mouth", "😶" }, { "smirk", "😏" },
    { "unamused", "😒" }, { "roll_eyes", "🙄" }, { "face_with_rolling_eyes", "🙄" },
    { "grimacing", "😬" }, { "relieved", "😌" }, { "pensive", "😔" }, { "sleepy", "😪" },
    { "sleeping", "😴" }, { "mask", "😷" }, { "face_with_thermometer", "🤒" },
    { "nauseated_face", "🤢" }, { "exploding_head", "🤯" }, { "face_with_head_bandage", "🤕" },
    { "sunglasses", "😎" }, { "nerd_face", "🤓" }, { "confused", "😕" },
    { "face_with_diagonal_mouth", "🫤" }, { "worried", "😟" }, { "slightly_frowning_face", "🙁" },
    { "frowning_face", "☹" }, { "open_mouth", "😮" }, { "hushed", "😯" }, { "astonished", "😲" },
    { "flushed", "😳" }, { "pleading_face", "🥺" }, { "fearful", "😨" }, { "cold_sweat", "😰" },
    { "cry", "😢" }, { "sob", "😭" }, { "scream", "😱" }, { "confounded", "😖" },
    { "persevere", "😣" }, { "disappointed", "😞" }, { "sweat", "😓" }, { "weary", "😩" },
    { "tired_face", "😫" }, { "yawning_face", "🥱" }, { "triumph", "😤" }, { "rage", "😡" },
    { "angry", "😠" }, { "skull", "💀" }, { "poop", "💩" }, { "hankey", "💩" }, { "clown_face", "🤡" },
    { "ghost", "👻" }, { "robot", "🤖" }, { "see_no_evil", "🙈" }, { "hear_no_evil", "🙉" },
    { "speak_no_evil", "🙊" }, { "heart", "❤" }, { "orange_heart", "🧡" }, { "yellow_heart", "💛" },
    { "green_heart", "💚" }, { "blue_heart", "💙" }, { "purple_heart", "💜" }, { "black_heart", "🖤" },
    { "broken_heart", "💔" }, { "sparkling_heart", "💖" }, { "heartpulse", "💗" }, { "100", "💯" },
    { "boom", "💥" }, { "collision", "💥" }, { "dizzy", "💫" }, { "zzz", "💤" }, { "wave", "👋" },
    { "raised_hand", "✋" }, { "hand", "✋" }, { "ok_hand", "👌" }, { "v", "✌" },
    { "crossed_fingers", "🤞" }, { "metal", "🤘" }, { "call_me_hand", "🤙" },
    { "point_left", "👈" }, { "point_right", "👉" }, { "point_up", "☝" }, { "point_down", "👇" },
    { "fist", "✊" }, { "punch", "👊" }, { "facepunch", "👊" }, { "clap", "👏" },
    { "raised_hands", "🙌" }, { "open_hands", "👐" }, { "handshake", "🤝" }, { "pray", "🙏" },
    { "writing_hand", "✍" }, { "muscle", "💪" }, { "eyes", "👀" }, { "eye", "👁" },
    { "brain", "🧠" }, { "facepalm", "🤦" }, { "man_facepalming", "🤦" },
    { "woman_facepalming", "🤦" }, { "shrug", "🤷" }, { "man_shrugging", "🤷" },
    { "woman_shrugging", "🤷" }, { "tada", "🎉" }, { "confetti_ball", "🎊" }, { "balloon", "🎈" },
    { "gift", "🎁" }, { "trophy", "🏆" }, { "medal", "🏅" }, { "fire", "🔥" }, { "star", "⭐" },
    { "star2", "🌟" }, { "sparkles", "✨" }, { "zap", "⚡" }, { "rocket", "🚀" }, { "bulb", "💡" },
    { "bell", "🔔" }, { "lock", "🔒" }, { "key", "🔑" }, { "hammer", "🔨" }, { "wrench", "🔧" },
    { "gear", "⚙" }, { "bug", "🐛" }, { "memo", "📝" }, { "pencil", "📝" }, { "pushpin", "📌" },
    { "paperclip", "📎" }, { "calendar", "📆" }, { "chart_with_upwards_trend", "📈" },
    { "hourglass", "⌛" }, { "watch", "⌚" }, { "coffee", "☕" }, { "beer", "🍺" }, { "beers", "🍻" },
    { "champagne", "🍾" }, { "pizza", "🍕" }, { "cake", "🍰" }, { "white_check_mark", "✅" },
    { "heavy_check_mark", "✔" }, { "ballot_box_with_check", "☑" }, { "x", "❌" },
    { "negative_squared_cross_mark", "❎" }, { "heavy_plus_sign", "➕" }, { "heavy_minus_sign", "➖" },
    { "question", "❓" }, { "grey_question", "❔" }, { "exclamation", "❗" },
    { "heavy_exclamation_mark", "❗" }, { "warning", "⚠" }, { "no_entry", "⛔" },
    { "no_entry_sign", "🚫" }, { "stop_sign", "🛑" }, { "arrow_up", "⬆" }, { "arrow_down", "⬇" },
    { "arrow_left", "⬅" }, { "arrow_right", "➡" }, { "repeat", "🔁" }, { "ok", "🆗" },
    { "new", "🆕" }, { "free", "🆓" }, { "up", "🆙" }, { "cool", "🆒" }, { "sos", "🆘" },
    { "red_circle", "🔴" }, { "large_blue_circle", "🔵" }, { "white_circle", "⚪" },
    { "black_circle", "⚫" }, { "green_circle", "🟢" }, { "yellow_circle", "🟡" },
    { "sunny", "☀" }, { "cloud", "☁" }, { "umbrella", "☔" }, { "snowflake", "❄" },
    { "rainbow", "🌈" }, { "earth_africa", "🌍" }, { "cat", "🐱" }, { "dog", "🐶" },
    { "unicorn", "🦄" }, { "turtle", "🐢" }, { "snail", "🐌" }, { "point_up_2", "👆" },
    { "salute", "🫡" }, { "saluting_face", "🫡" }, { "melting_face", "🫠" },
    { "hand_over_mouth", "🤭" }, { "face_with_hand_over_mouth", "🤭" }, { "partying_face", "🥳" },
    { "hugs", "🤗" }, { "hugging_face", "🤗" }, { "money_mouth_face", "🤑" }, { "lying_face", "🤥" },
    { "monocle_face", "🧐" }, { "face_with_monocle", "🧐" }, { "cowboy_hat_face", "🤠" },
    { "smiling_face_with_three_hearts", "🥰" }, { "smiling_imp", "😈" }, { "imp", "👿" },
    { "smile_cat", "😸" }, { "joy_cat", "😹" }, { "heart_eyes_cat", "😻" },
};

/* --------------------------------------------------------------------------------------------- */

const char *
emoji_by_name (const char *name)
{
    for (gsize i = 0; name != NULL && i < G_N_ELEMENTS (names); i++)
        if (strcmp (names[i].name, name) == 0)
            return names[i].symbol;
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

const char *
emoji_name_at (gsize index, const char **symbol)
{
    if (index >= G_N_ELEMENTS (names))
        return NULL;
    *symbol = names[index].symbol;
    return names[index].name;
}
