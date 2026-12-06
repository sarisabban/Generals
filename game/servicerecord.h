/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	servicerecord.h: Service Record, the online players' scores, kept by nobody in particular.
**
**	At the end of an online match every player's game signs a statement: the match (its ID, the
**	setup and every player's signature of its start: proof of who played) and how it ended for
**	that player (win, loss, surrender, disconnect; "ended": the host left while the match was
**	undecided; "void": the games went out of step). The statements go to the Nostr relays and
**	into user/online/records.txt. Whoever looks at a player works the scores out alone, from the
**	statements: nobody's own file counts, and nobody can add a match the others did not sign.
**
**	p2pnet.cpp checks each statement's signatures (the event's, and the start's) and passes
**	them here; this file only does the counting: who beat whom, the Elo scores, the history.
**
**	The rules (the same on every computer):
**	  - Each player's own statement says how it ended for them. A player with none: a
**	    disconnect if another player saw them leave while still in the match; a loss if an
**	    opponent claims the win; else unknown (not counted).
**	  - Between two human opponents: one who lost (loss, surrender, disconnect) against one
**	    still standing (win, or ended) is beaten by them. Both claiming the win (or a win against
**	    "ended" or "void") can't both be true: a dispute, a loss for both. Anything else: no
**	    result between them (both lost to someone else, or the match was stopped).
**	  - Elo: everyone starts at 1000; K = 40 for a player's first 20 rated matches, then 32; in
**	    a match against several opponents the changes are averaged; a disconnect costs 10 more.
**	  - Matches with no human opponents (players together against the computer) don't count.
*/
#pragma once
#ifndef PORT_SERVICERECORD_H
#define PORT_SERVICERECORD_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ServiceRecord {

enum Status : uint8_t { ST_NONE, ST_WIN, ST_LOSS, ST_SURRENDER, ST_DISCONNECT, ST_ENDED, ST_VOID };
const char *statusWord(Status s);	///< "win", "loss", ... ("" for ST_NONE)
Status statusFrom(const std::string &word);	///< ST_NONE if unknown

/// One player's signed statement about one match (already checked by the caller).
struct Statement {
	std::string eventId;		///< (ties: the lowest)
	std::string matchId;		///< 64 hex
	std::string author;			///< the player's key (one of the human slots)
	int64_t createdAt = 0;
	struct Slot { bool used = false, human = false; int team = 0; std::string key; };	///< team: 0 none, else 1..
	Slot slots[8];
	Status status = ST_NONE;
	std::vector<int> leftAlive;	///< slots the author saw leave while still in the match
};

enum Outcome : uint8_t { OUT_NONE, OUT_WIN, OUT_LOSS, OUT_SURRENDER, OUT_DISCONNECT };
const char *outcomeWord(Outcome o);	///< "win", "loss", "surrender", "disconnect", "no result"

struct Game {
	int64_t time = 0;			///< unix time (the match's first statement)
	std::string matchId;
	Outcome outcome = OUT_NONE;
	bool disputed = false;		///< two players claimed the win: counted as a loss
	int players = 0;			///< everyone in the match (people and the computer)
	double before = 1000, after = 1000;
};

struct Record {
	double elo = 1000;
	int wins = 0, losses = 0, surrenders = 0, disconnects = 0;
	int rated = 0;				///< matches that changed the score
	std::vector<Game> history;	///< newest first
};

const double START = 1000;

/// Every player's record from these statements (any order; duplicates and contradictions handled).
std::map<std::string, Record> compute(const std::vector<Statement> &statements);

/// The Elo score shown (rounded).
inline int shown(double elo) { return (int)(elo < 0 ? elo - 0.5 : elo + 0.5); }

} // namespace ServiceRecord

#endif
