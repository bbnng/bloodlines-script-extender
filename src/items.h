#ifndef BLSE_ITEMS_H
#define BLSE_ITEMS_H
// Item information (b0.5.29). The game parses vdata/items/<class>.txt (FileWeaponInfo_t::Parse,
// vampire.dll 0x10259f80) into a CUtlRBTree of item records at 0x1089d7c8 (+4 node array, +8
// allocated nodes, +0x16 nodes in use (unsigned short); node size 0x5f324, record at node +0xc; a
// node whose left child is itself is free). Record layout: +0 parsed flag, +8 classname[128], +0x88 printname[128], +0x108
// description[0x2000], +0x2388 infomodel[128], +0x2424 weight, +0x2428 item_flags, +0x2450
// item_type, +0x2558 item_worth, +0x255c player_sell. Read without calling game code.
//
// Changing items (b0.5.33): client.dll parses the same files into its own tree (0x10619938, found
// through GetFileWeaponInfoFromHandle 0x101a4770), and the barter screen prices items from that
// copy (Barter Buy/Sell Adjustment, 0x1007d600 / 0x1007d520); vampire.dll's copy is what the
// server reads (also weights). A change is written into both and remembered: records parsed later
// get it too (item_tick), and resetting writes the game's own value back.
#include "message_bus.h"
#include <windows.h>
#include <string>
#include <vector>
namespace blse {
struct ItemInfo {
    std::string classname, name, description, type, model;
    int price = 0, sell_price = 0, weight = 0, flags = 0;
};
// Points at the item tree of the analyzed vampire.dll; false on another build.
bool init_items(HMODULE vampire_dll, const char* build_profile);
// An engine restart begins: vampire.dll and client.dll go, with their records. Nothing is written
// until init_items binds the new ones (changes stay remembered and are applied to them).
void items_engine_restart();
// The tree to read (tests pass their own); null disables.
void set_item_tree(const void* tree);
bool item_info(const char* classname, ItemInfo& out);
std::vector<std::string> item_classes();
// Fields "name" (up to 127 characters), "description" (8191), "price", "sell_price", "weight"
// (whole numbers, 0..1000000000), and a weapon's ammunition: "ammo_name", "ammo_description",
// "ammo_price"; the value as text. 1: changed now; 0: remembered, the item is
// not loaded yet (or BLSE has not found the game's items yet: scripts run before that); -1: invalid
// (unknown field, bad number, too long, or items unavailable for this build).
int set_item(Owner owner, const char* classname, const char* field, const char* value);
// The game's own values back for every field this owner changed on the item; false if none.
bool reset_item(Owner owner, const char* classname);
void reset_items_of(Owner owner); // Python restart, a plugin disabled or unloaded
// At game frames: applies changes to newly parsed items and publishes blse.item_loaded (b0.5.34)
// for items parsed since the first look.
void item_tick(MessageBus* bus);
std::size_t item_change_count();
// For tests: client.dll's tree (null: none).
void set_client_item_tree(const void* tree);
// b0.5.35: items the game has not loaded yet. Their file (vdata/items/<class>.txt, through the game's
// file system) read the way FileWeaponInfo_t::Parse reads it: printname, description, item_type,
// infomodel, item_worth, player_sell (default: item_worth), weight, item_flags.
bool item_file_info(const char* classname, ItemInfo& out);
bool item_info_from_text(const char* classname, const std::string& text, ItemInfo& out); // tests
// Every item there is a file for (classnames), loaded or not.
std::vector<std::string> item_files();
// Record layout, exposed for tests.
constexpr std::size_t item_node_size = 0x5f324, item_record = 0xc;
constexpr std::size_t item_classname = 0x8, item_printname = 0x88, item_description = 0x108, item_model = 0x2388;
constexpr std::size_t item_weight = 0x2424, item_flags = 0x2428, item_type = 0x2450, item_worth = 0x2558, item_sell = 0x255c;
// b0.5.33: "Magazine" blocks (up to 3, 0x1093c bytes each) from +0x2668, parsed by 0x10258ef0: +0 Size,
// +4 ammo_worth, +0x14 Type, +0x118 ammoprintname[128], +0x198 ammodescription[0x2000]. The barter
// screen prices ammunition from the first one (client.dll 0x1007d611: fild [record+0x266c]).
constexpr std::size_t item_ammo_worth = 0x266c, item_ammo_name = 0x2780, item_ammo_description = 0x2800;

// 0.7.2: split bridge codec for item changes (blse.link.item).
enum ItemLinkOp : std::uint8_t { item_op_set = 0, item_op_reset = 1 };
struct ItemLinkMessage {
    std::uint8_t op = item_op_set;
    std::string owner;
    std::string classname;
    std::string field;
    std::string value;
};
std::string encode_item_link(const ItemLinkMessage& m);
bool decode_item_link(const void* data, std::size_t size, ItemLinkMessage& out);
}
#endif
