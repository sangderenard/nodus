#pragma once
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
// The exported machine tree owns the chassis identities. A control is
// addressed by its authored target and operation, never its display label.
class PlayerPermissions {
    std::set<std::string> racks_;
    std::map<std::pair<std::string,std::string>,bool> grants_;
public:
    PlayerPermissions(std::vector<std::istringstream> racks, std::vector<std::istringstream> permissions) {
        for (auto& line : racks) {
            std::string root, extra;
            if (!(line >> std::quoted(root)) || root.empty() || root.back()=='/' || line >> extra)
                throw std::runtime_error("Invalid map_player_rack chassis identity");
            racks_.insert(root);
        }
        for (auto& line : permissions) {
            std::string target, action, extra;
            bool allow{};
            if (!(line >> std::quoted(target) >> std::quoted(action) >> allow) ||
                target.empty() || action.empty() || line >> extra ||
                !grants_.emplace(std::make_pair(target,action),allow).second)
                throw std::runtime_error("Invalid or repeated map_player_permission");
        }
    }
    bool fitted(const std::string& identity) const {
        for (const auto& root : racks_)
            if (identity==root || identity.starts_with(root+"/")) return true;
        return false;
    }
    bool permits(const std::string& target, const std::string& action) const {
        const auto grant=grants_.find({target,action});
        return grant!=grants_.end() && grant->second && !fitted(target);
    }
};
}
