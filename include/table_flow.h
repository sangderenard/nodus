// A table's logical flow rows (ToolFlow, include/tool_api.h), paired into blocks and walked during one turn. The control
// half of Turing's dual IR (src/compiler/control_source.py: LoopBlock / WhileBlock, ConditionalBlock, StateMachineTick,
// LoopControlBlock) written as rows of a table stack between its operator rows. The scheduler (src/thread_manager.cpp)
// pairs the table's declared roles at the start of a turn and asks after() where the turn goes after each flow row.
#pragma once

#include "tool_api.h"

#include <cstdint>
#include <string>
#include <vector>

struct TableFlow {
    bool any = false;
    std::vector<ToolFlow> role;
    std::vector<double> case_value;
    std::vector<int> block;      // Else / Case / Default / End: the row that opened the block; Break / Continue: the
                                 // enclosing Loop's header, -1 for none (the table's turn itself)
    std::vector<int> end;        // Loop / If / Switch: its End row
    std::vector<int> else_row;   // If: its Else row, -1 for none
    std::vector<std::vector<int>> arms;  // Switch: its Case and Default rows, in order
    std::vector<int8_t> arm;     // If: the arm this turn took (0 true, 1 false), for its End's merge
    std::vector<int8_t> back;    // Loop: the next arrival is from its End or a Continue (kept across turns for a
                                 // once-per-turn loop: resume())
    std::vector<ToolFlowLoop> loop;  // Loop: its turn mode

    // Pair the blocks as brackets. False (with the reason) when they do not pair.
    bool pair(std::vector<ToolFlow> roles, std::vector<double> cases, std::vector<ToolFlowLoop> loops, std::string* why) {
        role = std::move(roles);
        case_value = std::move(cases);
        loop = std::move(loops);
        const int n = static_cast<int>(role.size());
        loop.resize(n, ToolFlowLoop::Run);
        block.assign(n, -1); end.assign(n, -1); else_row.assign(n, -1); arms.assign(n, {});
        arm.assign(n, 0); back.assign(n, 0);
        any = false;
        std::vector<int> open;
        auto fail = [&](int r, const char* what) {
            if (why) *why = "row " + std::to_string(r) + ": " + what;
            any = false;
            return false;
        };
        for (int r = 0; r < n; ++r) {
            const ToolFlow f = role[r];
            if (f == ToolFlow::None) continue;
            any = true;
            switch (f) {
                case ToolFlow::Loop: case ToolFlow::If: case ToolFlow::Switch: open.push_back(r); break;
                case ToolFlow::Else:
                    if (open.empty() || role[open.back()] != ToolFlow::If || else_row[open.back()] >= 0)
                        return fail(r, "an Else outside an If, or a second Else");
                    else_row[open.back()] = r; block[r] = open.back(); break;
                case ToolFlow::Case: case ToolFlow::Default:
                    if (open.empty() || role[open.back()] != ToolFlow::Switch) return fail(r, "a Case or Default outside a Switch");
                    if (f == ToolFlow::Default)
                        for (int a : arms[open.back()]) if (role[a] == ToolFlow::Default) return fail(r, "a second Default");
                    arms[open.back()].push_back(r); block[r] = open.back(); break;
                case ToolFlow::End:
                    if (open.empty()) return fail(r, "an End with no open Loop, If or Switch");
                    end[open.back()] = r; block[r] = open.back(); open.pop_back(); break;
                case ToolFlow::Break: case ToolFlow::Continue:
                    for (auto it = open.rbegin(); it != open.rend(); ++it)
                        if (role[*it] == ToolFlow::Loop) { block[r] = *it; break; }
                    break;
                default: break;
            }
        }
        if (!open.empty()) return fail(open.back(), "a Loop, If or Switch with no End");
        return true;
    }

    // A once-per-turn loop in the middle of its iterations: its row's own memory (ITool::flow_suspended) into this
    // turn's `back` at the start of the turn, and this turn's `back` into it at the end.
    std::vector<int8_t*> memory;  // Loop: its row's flow_suspended(), null for a Run loop
    void resume() {
        for (std::size_t r = 0; r < memory.size() && r < back.size(); ++r) if (memory[r]) back[r] = *memory[r];
    }
    void suspend() const {
        for (std::size_t r = 0; r < memory.size() && r < back.size(); ++r) if (memory[r]) *memory[r] = back[r];
    }

    // How the table arrives at this row (ToolStackContext::flow_arrival).
    int32_t arrival_at(int row) {
        if (row < 0 || row >= static_cast<int>(role.size())) return 0;
        if (role[row] == ToolFlow::Loop) { const int32_t a = back[row]; back[row] = 0; return a; }
        if (role[row] == ToolFlow::End && block[row] >= 0 && role[block[row]] == ToolFlow::If) return arm[block[row]];
        return 0;
    }

    // An Else, Case or Default row's block's End row.
    int end_of_block(int row) const { return end[block[row]]; }

    // The row the turn goes to after flow row `row` ran: `row_count` ends the turn.
    int after(int row, bool taken, double value, int row_count) {
        switch (role[row]) {
            case ToolFlow::If:
                arm[row] = taken ? 0 : 1;
                if (taken) return row + 1;
                return else_row[row] >= 0 ? else_row[row] + 1 : end[row];
            case ToolFlow::Switch: {
                int fallback = -1;
                for (int a : arms[row]) {
                    if (role[a] == ToolFlow::Default) fallback = a;
                    else if (case_value[a] == value) return a + 1;
                }
                return fallback >= 0 ? fallback + 1 : end[row];
            }
            case ToolFlow::End:
                if (role[block[row]] == ToolFlow::Loop) return iterate(block[row], row_count);
                return row + 1;
            case ToolFlow::Break:
                if (!taken) return row + 1;
                if (block[row] < 0) return row_count;
                back[block[row]] = 0;
                return end[block[row]] + 1;
            case ToolFlow::Continue:
                if (!taken) return row + 1;
                if (block[row] < 0) return 0;
                return iterate(block[row], row_count);
            default: return row + 1;
        }
    }

private:
    // The loop at header `l` goes round: within the turn (Run), or once per turn (on below its End, or the turn ends).
    int iterate(int l, int row_count) {
        back[l] = 1;
        switch (loop[l]) {
            case ToolFlowLoop::OnceThenOn: return end[l] + 1;
            case ToolFlowLoop::OnceThenStop: return row_count;
            default: return l;
        }
    }
};
