#ifndef READER_KALAHA_KALAHA_H_
#define READER_KALAHA_KALAHA_H_

#include <array>
#include <cstdint>
#include <vector>

// Kalah with classic rules. Board indices run counter-clockwise:
//   South pits 0..n-1, South store n, North pits n+1..2n, North store 2n+1.
// South plays the bottom row left to right; North the top row right to left.
namespace kalaha {

constexpr int kMinPits = 3;
constexpr int kMaxPits = 8;
constexpr int kMinStones = 1;
constexpr int kMaxStones = 8;

enum Player : uint8_t { kSouth = 0, kNorth = 1 };

struct MoveResult {
    int last = -1;      // index of the last stone sown
    bool extra = false;    // last stone in the mover's store: move again
    int captured = 0;      // stones won by a capture (0 = none)
    bool over = false;     // the game ended with this move
};

class Game {
public:
    void Reset(int pits, int stones);

    int pits() const { return n_; }
    int size() const { return 2 * n_ + 2; }
    int at(int index) const { return board_[index]; }
    Player turn() const { return turn_; }
    bool over() const { return over_; }

    int Store(Player p) const { return p == kSouth ? n_ : 2 * n_ + 1; }
    // Board index of a player's k-th pit, counted in sowing order.
    int Pit(Player p, int k) const { return p == kSouth ? k : n_ + 1 + k; }
    int Opposite(int index) const { return 2 * n_ - index; }
    bool Legal(int k) const { return !over_ && board_[Pit(turn_, k)] > 0; }

    // Sows the current player's k-th pit. `path` receives every index a
    // stone was dropped into, in order.
    MoveResult Play(int k, std::vector<int>* path = nullptr);

private:
    bool SideEmpty(Player p) const;

    int n_ = 6;
    std::array<uint8_t, 2 * kMaxPits + 2> board_ = {};
    Player turn_ = kSouth;
    bool over_ = false;
};

// Device opponent: depth-limited alpha-beta search (hard) or a greedy pick
// with some randomness (easy). Returns the pit k for the current player.
int ChooseMove(const Game& game, bool hard);

}  // namespace kalaha

#endif  // READER_KALAHA_KALAHA_H_
