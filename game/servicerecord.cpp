/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	servicerecord.cpp: the counting of Service Record (see servicerecord.h for the rules).
*/
#include "servicerecord.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ServiceRecord {

static const char *const STATUS_WORDS[] = {"", "win", "loss", "surrender", "disconnect", "ended", "void"};

const char *statusWord(Status s) { return s <= ST_VOID ? STATUS_WORDS[s] : ""; }

Status statusFrom(const std::string &word)
{
	for (int i = ST_WIN; i <= ST_VOID; ++i) if (word == STATUS_WORDS[i]) return (Status)i;
	return ST_NONE;
}

const char *outcomeWord(Outcome o)
{
	switch (o) {
		case OUT_WIN: return "win";
		case OUT_LOSS: return "loss";
		case OUT_SURRENDER: return "surrender";
		case OUT_DISCONNECT: return "disconnect";
		default: return "no result";
	}
}

namespace {

const double K_NEW = 40, K = 32, DISCONNECT_COST = 10;
const int NEW_MATCHES = 20;

bool losing(Status s) { return s == ST_LOSS || s == ST_SURRENDER || s == ST_DISCONNECT; }
bool standing(Status s) { return s == ST_WIN || s == ST_ENDED; }

/// Between two opponents: 1 a beat b, -1 b beat a, 2 a dispute (both lose it), 0 no result.
int pairResult(Status a, Status b)
{
	if (a == ST_NONE || b == ST_NONE) return 0;
	if (losing(a) && losing(b)) return 0;
	if (losing(a) && standing(b)) return -1;
	if (standing(a) && losing(b)) return 1;
	if ((a == ST_WIN && (b == ST_WIN || b == ST_ENDED || b == ST_VOID)) || (b == ST_WIN && (a == ST_ENDED || a == ST_VOID))) return 2;
	return 0;	// (both stopped, out of step, or one out of step and the other beaten)
}

bool sameSlots(const Statement &a, const Statement &b)
{
	for (int i = 0; i < 8; ++i) {
		const Statement::Slot &x = a.slots[i], &y = b.slots[i];
		if (x.used != y.used || x.human != y.human || x.team != y.team || x.key != y.key) return false;
	}
	return true;
}

bool opponents(const Statement::Slot &a, const Statement::Slot &b) { return a.team == 0 || a.team != b.team; }

bool earlier(const Statement *a, const Statement *b)
{
	if (a->createdAt != b->createdAt) return a->createdAt < b->createdAt;
	return a->eventId < b->eventId;
}

struct Match {
	std::string id;
	int64_t time = 0;
	const Statement *ref = nullptr;			// the slot table
	std::map<std::string, const Statement *> by;	// author -> their statement (the earliest)
};

} // namespace

std::map<std::string, Record> compute(const std::vector<Statement> &statements)
{
	// the matches: each one's slot table from its earliest statement; statements that disagree
	// with it, or that are not from one of its players, are left out; one statement per player
	std::map<std::string, std::vector<const Statement *>> byMatch;
	for (const Statement &s : statements) byMatch[s.matchId].push_back(&s);
	std::vector<Match> matches;
	for (auto &kv : byMatch) {
		std::vector<const Statement *> &v = kv.second;
		std::sort(v.begin(), v.end(), earlier);
		Match m;
		m.id = kv.first;
		m.ref = v.front();
		std::set<std::string> keys;
		bool ok = true, opposed = false;
		for (int i = 0; i < 8; ++i) {
			const Statement::Slot &a = m.ref->slots[i];
			if (!a.used || !a.human) continue;
			if (a.key.empty() || !keys.insert(a.key).second) ok = false;	// (one key in two places: not a real match)
			for (int j = i + 1; j < 8; ++j)
				if (m.ref->slots[j].used && m.ref->slots[j].human && opponents(a, m.ref->slots[j])) opposed = true;
		}
		if (!ok || !opposed) continue;
		for (const Statement *s : v) {
			if (!sameSlots(*s, *m.ref) || !keys.count(s->author) || m.by.count(s->author)) continue;
			m.by[s->author] = s;
			if (m.by.size() == 1 || s->createdAt < m.time) m.time = s->createdAt;
		}
		if (!m.by.empty()) matches.push_back(m);
	}
	std::sort(matches.begin(), matches.end(), [](const Match &a, const Match &b) { return a.time != b.time ? a.time < b.time : a.id < b.id; });

	std::map<std::string, Record> rec;
	for (const Match &m : matches) {
		const Statement::Slot *sl = m.ref->slots;
		int players = 0;
		for (int i = 0; i < 8; ++i) if (sl[i].used) ++players;
		// how it ended for each player
		Status st[8] = {};
		for (int i = 0; i < 8; ++i) {
			if (!sl[i].used || !sl[i].human) continue;
			auto own = m.by.find(sl[i].key);
			if (own != m.by.end()) st[i] = own->second->status;
		}
		for (int i = 0; i < 8; ++i) {	// no word of their own: seen leaving while still in it
			if (!sl[i].used || !sl[i].human || st[i] != ST_NONE) continue;
			for (auto &kv : m.by)
				if (std::find(kv.second->leftAlive.begin(), kv.second->leftAlive.end(), i) != kv.second->leftAlive.end()) st[i] = ST_DISCONNECT;
		}
		for (int i = 0; i < 8; ++i) {	// still no word: beaten, if an opponent claims the win
			if (!sl[i].used || !sl[i].human || st[i] != ST_NONE) continue;
			for (int j = 0; j < 8; ++j)
				if (j != i && sl[j].used && sl[j].human && opponents(sl[i], sl[j]) && m.by.count(sl[j].key) && m.by.at(sl[j].key)->status == ST_WIN) st[i] = ST_LOSS;
		}
		// who beat whom, and the scores (from everyone's score before this match)
		double before[8] = {};
		for (int i = 0; i < 8; ++i) if (sl[i].used && sl[i].human) before[i] = rec.count(sl[i].key) ? rec[sl[i].key].elo : START;
		for (int i = 0; i < 8; ++i) {
			if (!sl[i].used || !sl[i].human) continue;
			double sum = 0;
			int pairs = 0;
			bool disputed = false, beatSomeone = false, opposed = false;
			for (int j = 0; j < 8; ++j) {
				if (j == i || !sl[j].used || !sl[j].human || !opponents(sl[i], sl[j])) continue;
				opposed = true;
				const int r = pairResult(st[i], st[j]);
				if (r == 0) continue;
				const double expected = 1.0 / (1.0 + std::pow(10.0, (before[j] - before[i]) / 400.0));
				const double score = r == 1 ? 1.0 : 0.0;
				if (r == 2) disputed = true;
				if (r == 1) beatSomeone = true;
				sum += score - expected;
				++pairs;
			}
			if (st[i] == ST_NONE && pairs == 0) continue;	// (nothing known about this player here)
			Record &r = rec[sl[i].key];
			Game g;
			g.time = m.time;
			g.matchId = m.id;
			g.players = players;
			g.disputed = disputed;
			g.before = before[i];
			double delta = 0;
			if (pairs) {
				delta = (r.rated < NEW_MATCHES ? K_NEW : K) * sum / pairs;
				++r.rated;
			}
			if (st[i] == ST_DISCONNECT && opposed) delta -= DISCONNECT_COST;
			switch (st[i]) {
				case ST_DISCONNECT: g.outcome = OUT_DISCONNECT; ++r.disconnects; break;
				case ST_SURRENDER: g.outcome = OUT_SURRENDER; ++r.surrenders; break;
				default:
					if (disputed || st[i] == ST_LOSS) { g.outcome = OUT_LOSS; ++r.losses; }
					else if (st[i] == ST_WIN || (st[i] == ST_ENDED && beatSomeone)) { g.outcome = OUT_WIN; ++r.wins; }
					else g.outcome = OUT_NONE;
					break;
			}
			r.elo = before[i] + delta;
			g.after = r.elo;
			r.history.push_back(g);
		}
	}
	for (auto &kv : rec) std::reverse(kv.second.history.begin(), kv.second.history.end());
	return rec;
}

} // namespace ServiceRecord
