#include "kalaha/kalaha.h"

#include <algorithm>
#include <climits>

#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace kalaha {

void Game::Reset(int pits, int stones) {
    n_ = std::clamp(pits, kMinPits, kMaxPits);
    stones = std::clamp(stones, kMinStones, kMaxStones);
    board_.fill(0);
    for (int k = 0; k < n_; ++k) {
        board_[Pit(kSouth, k)] = static_cast<uint8_t>(stones);
        board_[Pit(kNorth, k)] = static_cast<uint8_t>(stones);
    }
    turn_ = kSouth;
    over_ = false;
}

bool Game::SideEmpty(Player p) const {
    for (int k = 0; k < n_; ++k) {
        if (board_[Pit(p, k)] > 0) {
            return false;
        }
    }
    return true;
}

MoveResult Game::Play(int k, std::vector<int>* path) {
    MoveResult result;
    if (!Legal(k)) {
        return result;
    }
    const Player me = turn_;
    const int skip = Store(me == kSouth ? kNorth : kSouth);
    int index = Pit(me, k);
    int stones = board_[index];
    board_[index] = 0;
    while (stones > 0) {
        index = (index + 1) % size();
        if (index == skip) {
            continue;
        }
        ++board_[index];
        --stones;
        if (path != nullptr) {
            path->push_back(index);
        }
    }
    result.last = index;

    const bool own_pit = me == kSouth ? index < n_ : index > n_ && index < 2 * n_ + 1;
    if (index == Store(me)) {
        result.extra = true;
    } else if (own_pit && board_[index] == 1 && board_[Opposite(index)] > 0) {
        result.captured = board_[index] + board_[Opposite(index)];
        board_[Store(me)] += result.captured;
        board_[index] = 0;
        board_[Opposite(index)] = 0;
    }

    if (SideEmpty(kSouth) || SideEmpty(kNorth)) {
        // Each player keeps the stones left on their own side.
        for (Player p : {kSouth, kNorth}) {
            for (int j = 0; j < n_; ++j) {
                board_[Store(p)] += board_[Pit(p, j)];
                board_[Pit(p, j)] = 0;
            }
        }
        over_ = true;
        result.over = true;
        result.extra = false;
        return result;
    }
    if (!result.extra) {
        turn_ = me == kSouth ? kNorth : kSouth;
    }
    return result;
}

namespace {

int g_nodes = 0;

int Score(const Game& g, Player me) {
    const Player them = me == kSouth ? kNorth : kSouth;
    return g.at(g.Store(me)) - g.at(g.Store(them));
}

// Negamax-style alpha-beta from `me`'s point of view; extra turns keep the
// same side to move.
int Search(const Game& g, Player me, int depth, int alpha, int beta) {
    if (++g_nodes % 4000 == 0) {
        vTaskDelay(1);  // let the idle task feed the watchdog
    }
    if (g.over() || depth == 0) {
        return Score(g, me) * 100;
    }
    const bool maximizing = g.turn() == me;
    int best = maximizing ? INT_MIN : INT_MAX;
    for (int k = 0; k < g.pits(); ++k) {
        if (!g.Legal(k)) {
            continue;
        }
        Game next = g;
        next.Play(k);
        const int value = Search(next, me, depth - 1, alpha, beta);
        if (maximizing) {
            best = std::max(best, value);
            alpha = std::max(alpha, value);
        } else {
            best = std::min(best, value);
            beta = std::min(beta, value);
        }
        if (beta <= alpha) {
            break;
        }
    }
    return best;
}

}  // namespace

int ChooseMove(const Game& game, bool hard) {
    const Player me = game.turn();
    std::vector<int> moves;
    std::vector<int> values;
    for (int k = 0; k < game.pits(); ++k) {
        if (!game.Legal(k)) {
            continue;
        }
        Game next = game;
        const MoveResult r = next.Play(k);
        int value;
        if (hard) {
            g_nodes = 0;
            value = Search(next, me, game.pits() > 6 ? 5 : 6, INT_MIN, INT_MAX);
        } else {
            value = Score(next, me) * 100 + (r.extra ? 150 : 0);
        }
        moves.push_back(k);
        values.push_back(value);
    }
    if (moves.empty()) {
        return 0;
    }
    const int best = *std::max_element(values.begin(), values.end());
    // Easy: any move within a stone of the best, and now and then any move.
    const int slack = hard ? 0 : 100;
    std::vector<int> picks;
    for (size_t i = 0; i < moves.size(); ++i) {
        if (values[i] >= best - slack) {
            picks.push_back(moves[i]);
        }
    }
    if (!hard && esp_random() % 4 == 0) {
        picks = moves;
    }
    return picks[esp_random() % picks.size()];
}

}  // namespace kalaha
