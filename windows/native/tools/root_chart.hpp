#ifndef BOSHIAMY_ROOT_CHART_HPP
#define BOSHIAMY_ROOT_CHART_HPP
namespace boshiamy {
/** 字根表的一列；margin 是寫在表格右側空白處的補充字根。 */
struct RootChartRow { int height; const wchar_t *key, *shape, *sound, *meaning, *supplement, *margin = L""; };
// 私用區字元是繪圖代碼，不主張它們是某個 Unicode 字元；色塊見 root_chart_glyphs.hpp。
inline constexpr RootChartRow root_chart_rows[] = {
    {38, L"A", L"人（金） 寸", L"也", L"丶（一點）", L""},
    {38, L"B", L"阝 \uE021", L"半（羊） 不 比", L"人 入 丷 氵 匕（二點）", L"八"},
    {68, L"C", L"", L"西 夕", L"車（Car） 中央（Center）\n（虫 亘 史 串 里 室 田 戶 巴 尸）", L"七"},
    {38, L"D", L"力 夕", L"大 刀 鬥 歹 豆（且）斗 勿 鼎", L"日（Day）（曰 月）", L"的"},
    {38, L"E", L"\uE000 \uE001 \uE002 山 心 小 爪", L"尹（\uE038 \uE039 丑 \uE033 \uE034） \uE03A 與", L"少 西 丌 也 且 手 刂", L"一"},
    {68, L"F", L"\uE009 \uE00A \uE00B\n\uE00C \uE00D（\uE00E \uE00F）", L"方 戶 飛 \uE031\uE032\n匚（匕 亡 言 乙）",
     L"火 \uE026 \uE027 \uE028 \uE029 \uE02A \uE02B \uE02C\n手 皿 田 由（四點）", L"四"},
    {60, L"G", L"", L"千（\uE035 \uE036 \uE037 毛）\n甘 瓜 夾 白 \uE03B（片）", L"女（Girl）", L""},
    {38, L"H", L"月（朋）", L"乎 禾 么", L"手（Hand）（手主手）心（Heart）（小）", L""},
    {38, L"I", L"工 言（i） 丨 丨 丨", L"", L"我（I）（戈）", L"", L"欠"},
    {38, L"J", L"才", L"井 央 束 交 其（其） 久（欠）", L"大（直交）", L"十"},
    {60, L"K", L"以 代 長 尺", L"开 气 其 五（ㄨ） ㄅ", L"王（King）（王） \uE02D \uE02E \uE02F\n斤（kg）（斤）", L"九", L"黃"},
    {38, L"L", L"ㄑ（乙） 厂（广）", L"立（一半） 來（來） 未 庶 兩 皿", L"", L"六"},
    {60, L"M", L"田 冊 凹\n乡（乡少）", L"米（書米） 目（且）\n毛 禾 門 馬 一", L"", L""},
    {60, L"N", L"勺 一（ㄣ）\n冂（巾角）", L"寅 鳥 人（捺）", L"", L""},
    {38, L"O", L"口 囗 \uE023 \uE024 \uE025", L"", L"", L"O"},
    {38, L"P", L"尸（巴）", L"皮 平 卜 片 欠 八（撒）", L"亻（People）", L"", L"至"},
    {38, L"Q", L"田（里） 回（里）", L"弓 骨", L"\uE010 \uE011 \uE012 \uE013 \uE014 \uE015 \uE022（Bar. B. Q）", L"", L"兼永"},
    {38, L"R", L"乃 几", L"耳（耳） 儿 爾", L"\uE016 \uE017（臣） \uE018 \uE019 \uE01A", L"二"},
    {60, L"S", L"", L"小（小个） 少（少） 系 身 世\n糸 皿 生（牛 牛 牛 牛 生）", L"\uE01B \uE01C \uE01D \uE01E \uE01F \uE020", L"三"},
    {38, L"T", L"丁 一 マ", L"去（云）", L"木\uE030（Tree）", L""},
    {60, L"U", L"山（幽） 人", L"永 月（月夕）\n千 子 雨 又 魚", L"", L"", L"才"},
    {38, L"V", L"ノ", L"弗 彡（万）", L"佳（Very good）（隹）", L"", L"禾鬼"},
    {38, L"W", L"么（玄之） 了", L"文（旅） 午 垂（垂） 瓦 鳥 馬", L"水（Water）（氵 水 永） 土", L"五"},
    {38, L"X", L"\uE003 \uE004 \uE005（斜交）", L"食 氏（氏） 升 電（龜）", L"", L"", L"牙"},
    {38, L"Y", L"\uE006", L"刁 一", L"", L"", L"土土"},
    {38, L"Z", L"\uE007 \uE008（九孔）", L"竹 子 舟 止 片 卜 乍", L"", L""},
};
}
#endif
