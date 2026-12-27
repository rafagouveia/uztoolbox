// What a model is made of, to hide and show (owner 2026-12-26: "to tentando ver o corpo mais a cela ta por cima" - I am trying to see the body, but the saddle lies over it).
// One piece for each node with a mesh, under a name one can read; what belongs together is one piece.
#pragma once
#include "model.hpp"

#include <bitset>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace catalog {

using Hidden = std::bitset<256>;   // draws of the mesh on the card that are left out; a draw after these always stays

struct PieceTable {   // <folder of the creature>/Docs/pieces.json, only where the names of the file are not enough
    std::map<std::string, std::vector<std::string>> pieces;   // {"pieces": {"Hair": ["preview_Hair", "preview_HairLocks"]}}: nodes or materials of the file
    std::set<std::string> always;                             // {"always": ["Skirt"]}: the base garment of a human figure. It covers what is not shown, and has no switch
};
PieceTable read_pieces(const std::filesystem::path& file);    // empty without the file, or when it cannot be read

struct Piece {
    std::string name;
    std::vector<std::size_t> draws;
    std::size_t triangles = 0;
    bool always = false;
};
std::string piece_name(const std::string& node);              // preview_HairLocks: Hair locks; Eye_L: Eyes
std::vector<Piece> pieces_of(const Model& model, const PieceTable& table = {});   // in the order of the file
struct Option { std::string label, picture; std::size_t triangles = 0; };   // the picture as seen from the project
struct WornOne { std::string name; std::vector<Option> options; };            // of the pieces with this word in "choice" one is worn at a time (the saddles of a horse); pieces_of leaves them out
struct TileRow { std::string name; const std::vector<Option>* options = nullptr; std::string now; bool none = true, locked = false; };   // to choose from with pictures; none: one tile more, for none of them; locked: shown, but not to be chosen
std::vector<WornOne> choices_of(const Mesh& mesh);
bool same_piece(const std::string& a, const std::string& b);  // whatever the case, the spaces and the signs

struct PieceChoice {   // by name: it holds when the file is another one
    std::set<std::string> hidden;
    std::string only;                                         // this one alone; `hidden` waits
    bool shows(const Piece& piece, const std::vector<Piece>& all) const;
    bool operator==(const PieceChoice&) const = default;
};

}  // namespace catalog
