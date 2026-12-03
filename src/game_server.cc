/*
 *   The Chinese Checkers GameServer.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 *
 *  Gnome Chinese Checkers
 *  Copyright (C) 1999-2003 Loban Rahman
 *  Copyright (C) 2005-2026 Ben Levitt
 */

#include <iostream>
#include <sstream>
#include <vector>
#include <algorithm>
#include <random>
#include <glibmm/main.h>
#include <sigc++/bind.h>
#include <sigc++/bind_return.h>

#include "utility.hh"
#include "game_server.hh"
#if !defined(CHEECH_IOS)
#include "ajax_server.hh"
#endif

// #define DEBUG_SERVER 1


using namespace std;

#if defined(CHEECH_IOS)
// std::random_shuffle was removed in C++17; provide an equivalent for iOS.
namespace {
template <class It>
void random_shuffle(It first, It last)
{
	static std::mt19937 gen(std::random_device{}());
	std::shuffle(first, last, gen);
}
}
#endif
using namespace Net;

GameServer::Player::Player(Conn *socket_, Glib::ustring name_,
	unsigned int color_, Glib::ustring location_,
	unsigned int heartbeat_, bool spectator_, unsigned int id_,
	bool wants_player_ids_, bool host_)
	:socket(socket_),
	 name(name_),
	 color(color_),
	 location(location_),
	 heartbeat(heartbeat_),
	 spectator(spectator_),
	 id(id_),
	 wants_player_ids(wants_player_ids_),
	 host(host_)
{
}


GameServer::GameServer(unsigned int port, unsigned int num_players,
					  bool long_jumps, bool hop_others, bool stop_others)
	:_players(7), // the _players vector is 1-based!! (0 is not used)
	 _spectators(0), // the _spectators vector is 0-based
	 _num_connected_players(0),
	 _num_players(num_players),
	 _heartbeat(0),
	 _port(port),
	 _long_jumps(long_jumps),
	 _hop_others(hop_others),
	 _stop_others(stop_others),
	 _current_player(0),
	 _move_count(1),
	 _next_player_id(0)
{
	_board = NULL;
	_socket.evt_connection_available.connect(sigc::mem_fun(*this,
		&GameServer::add_client));

	Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(*this,
		&GameServer::heartbeat_players), true), HEARTBEAT_TIME * 1000);
}


GameServer::~GameServer()
{
	// Close every accepted connection so its fd watch can never call into
	// this partly-destroyed object.  The sockets null themselves out of the
	// player/spectator tables first, so each close()'s evt_closed lands in
	// remove_client()'s anonymous path, which frees the connection on a
	// later main-loop iteration (never here: deleting a Conn inside its own
	// signal is a use-after-free).
	_socket.close();

	for (unsigned int i = 1; i <= 6; i++)
	{
		Net::Conn *c = _players[i].socket;
		_players[i].socket = NULL;
		if (c)
			c->close();
	}

	for (unsigned int i = 0; i < _spectators.size(); i++)
	{
		Net::Conn *c = _spectators[i].socket;
		_spectators[i].socket = NULL;
		if (c)
			c->close();
	}

	if (_board)
		delete _board;
}


const Net::Server& GameServer::getSocket() const
{
	return _socket;
}


unsigned int GameServer::get_num_players() const
{
	return _num_players;
}


bool GameServer::ready() const
{
	return (_socket.ready());
}


void GameServer::parse_command(Glib::ustring message)
{
	util::trim(message);

	Glib::ustring command, arguments;
	Glib::ustring::size_type seperator = message.find_first_of(" ");

	if (seperator == Glib::ustring::npos)
		command = message;
	else
	{
		command = message.substr(0, seperator);
		arguments = message.substr(seperator+1, message.length()-seperator-1);
	}
	util::trim(command);
	util::trim(arguments);

#ifdef DEBUG_SERVER
	cerr << "GameServer Console : Command = \"" << command << "\", Args = \""
		<< arguments << "\"" << endl;
#endif

	if (command == "start")
		new_game();
	else if (command == "restart")
		restart_game();
	else if (command == "end")
		end_game();
	else if (command == "pack")
		pack_players();
	else if (command == "rotate")
		rotate_players();
	else if (command == "shuffle")
		shuffle_players();
	else if (command == "resync")
	{
		for (unsigned int i = 1; i <= 6; i++)
			if (_players[i].socket != 0)
				prepare_player(_players[i].socket);
		for (unsigned int i = 0; i < _spectators.size(); i++)
			if (_spectators[i].socket != 0)
				prepare_player(_spectators[i].socket);
	}
	else if (command == "kick" || command == "k")
		if (!arguments.empty())
			kick_player(util::from_str<unsigned int>(arguments));
		else
			evt_message("Bad arguments for command \"kick\"\n");
	else if (command == "list" || command == "l")
	{
		for (unsigned int i = 1; i <= 6; i++)
			if (_players[i].socket != 0)
				evt_message(util::to_str(i) + ": " + _players[i].name);
		for (unsigned int i = 0; i < _spectators.size(); i++)
			if (_spectators[i].socket != 0)
				evt_message(util::to_str(i+7) + ": " + _spectators[i].name + " (spectator)");
	}
	else if (command == "help" || command == "?")
		help();
	else
	{
		evt_message("Unknown command : " + command);
		help();
	}
}


void GameServer::help()
{
	evt_message("Available commands: start, restart, end, pack, "
				"rotate, shuffle, resync, list, kick #, help");
}


void GameServer::new_game()
{
	end_game();

	if (_socket.listen(_port, true))
	{
		restart_game();
	}
	else
	{
		Glib::ustring message = "Failed to start a game using port "
			+ util::to_str(_port) + ".";
		evt_message(message);
	}
}


void GameServer::restart_game()
{
	if (!ready())
		return;

	if (!_board)
	{
		_board = new GameBoard(_num_players, _long_jumps, _hop_others,
							   _stop_others);
		_board->evt_player_finished.connect(sigc::mem_fun(*this,
			&GameServer::player_finish));
		_board->evt_game_over.connect(sigc::mem_fun(*this,
									  &GameServer::game_over));
	}
	else
		_board->reconfigure_board(_num_players, _long_jumps, _hop_others,
								  _stop_others);

	_undo_stack.clear();
	_redo_stack.clear();
	_move_count = 1;
	recount_connected_players();

	Glib::ustring message = "Starting a new game for " +
		util::to_str(_board->get_num_players()) + " player(s) ...";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";

	pack_players();
	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket != 0)
			prepare_player(_players[i].socket);
	for (unsigned int i = 0; i < _spectators.size(); i++)
		if (_spectators[i].socket != 0)
			prepare_player(_spectators[i].socket);

	_current_player = 1;
	game_turn(1);
}


void GameServer::end_game()
{
	if (!ready())
		return;

	Glib::ustring message = "Ending the current game ...";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";

	_current_player = 0;
	game_turn(0);

	_socket.close();

	// Null every table entry BEFORE closing: close() emits evt_closed
	// synchronously, and remove_client would otherwise erase the spectator
	// (making pop_back() below run on a vector it already shrank — or on an
	// empty one) and broadcast to the remaining connections mid-teardown.
	// This mirrors ~GameServer.
	for (unsigned int i = 1; i <= 6; i++)
	{
		Net::Conn *c = _players[i].socket;
		_players[i].socket = NULL;
		if (c)
			c->close();
	}

	for (unsigned int i = 0; i < _spectators.size(); i++)
	{
		Net::Conn *c = _spectators[i].socket;
		_spectators[i].socket = NULL;
		if (c)
			c->close();
	}
	_spectators.clear();
	_num_connected_players = 0;
}


Glib::ustring GameServer::save_state() const
{
	Glib::ustring out = "players "
		+ util::to_str(_board ? _board->get_num_players() : _num_players)
		+ "\nrules "
		+ util::to_str(_long_jumps ? 1 : 0) + " "
		+ util::to_str(_hop_others ? 1 : 0) + " "
		+ util::to_str(_stop_others ? 1 : 0)
		+ "\nturn " + util::to_str(_current_player)
		+ "\nmoves " + util::to_str(_move_count)
		+ "\npegs";
	for (unsigned int i = 0; i < GameBoard::SIZE; i++)
		out += " " + util::to_str(_board && (*_board)[i]
			? (*_board)[i]->get_current_player() : 0);
	out += "\n";
	return out;
}


bool GameServer::load_state(const Glib::ustring& state)
{
	if (!_board)
		return false;

	std::istringstream lines(std::string(state.c_str()));
	std::string line;
	while (std::getline(lines, line))
	{
		std::istringstream in(line);
		std::string key;
		in >> key;
		if (key == "turn")
		{
			unsigned int turn = 0;
			if (in >> turn && turn <= 6)
				_current_player = turn;
		}
		else if (key == "moves")
		{
			unsigned int moves = 0;
			if (in >> moves && moves > 0)
				_move_count = moves;
		}
		else if (key == "pegs")
		{
			for (unsigned int i = 0; i < GameBoard::SIZE; i++)
			{
				unsigned int player = 0;
				in >> player;
				if ((*_board)[i])
					(*_board)[i]->set_current_player(player);
			}
		}
	}

	_board->reset_peg_lists();
	_board->recompute_zobrist();
	return true;
}


void GameServer::reconfigure_game(unsigned int num_players, bool long_jumps,
								  bool hop_others, bool stop_others)
{
	_num_players = num_players;
	_long_jumps = long_jumps;
	_hop_others = hop_others;
	_stop_others = stop_others;

	restart_game();
}


void GameServer::pack_players()
{
	if (!ready())
		return;

	for (unsigned int i = 1; i <= 5; i++)
	{
		if (_players[i].socket == 0)
		{
			unsigned int j;
			for (j = i + 1; j <= 6 && _players[j].socket == 0; j++);
			if (j > 6)
				return;
			swap(_players[i], _players[j]);
		}
	}
}


void GameServer::rotate_players()
{
	if (!ready())
		return;

	Glib::ustring message = "Rotating players ...";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";

	rotate(_players.begin() + 1, _players.begin() + 2, _players.end());
	restart_game();
}


void GameServer::shuffle_players()
{
	if (!ready())
		return;

	Glib::ustring message = "Shuffling players ...";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";

	std::mt19937 rng(std::random_device{}());
	std::shuffle(_players.begin() + 1, _players.end(), rng);
	restart_game();
}


void GameServer::kick_player(unsigned int posn)
{
	if (!ready())
		return;

	if (posn >= 1 && posn <= 6 && _players[posn].socket != NULL)
	{
		Glib::ustring message = "Kicking " + _players[posn].name
			+ " (Player #" + util::to_str(posn) + ") ...";
		evt_message(message);
		*this << "CLIENT_MESSAGE " + message + "\n";

		Net::Conn *kicked = _players[posn].socket;
		kicked->close();
	}
	else if (posn >= 7 && posn <= _spectators.size()+6 &&
		_spectators[posn-7].socket != NULL)
	{
		Glib::ustring message = "Kicking " + _spectators[posn-7].name
			+ " (Spectator #" + util::to_str(posn-6) + ") ...";
		evt_message(message);
		*this << "CLIENT_MESSAGE " + message + "\n";

		Net::Conn *kicked = _spectators[posn-7].socket;
		kicked->close();
	}
	else
	{
		evt_message("Player #" + util::to_str(posn) + " does not exist.");
		return;
	}

}


GameServer& GameServer::operator<<(const Glib::ustring& text)
{
	std::vector<Conn*> stalled;

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket != 0 &&
			_players[i].socket->write(text) == Conn::writeBackpressure)
				stalled.push_back(_players[i].socket);

	for (unsigned int i = 0; i < _spectators.size(); i++)
		if (_spectators[i].socket != 0 &&
			_spectators[i].socket->write(text) == Conn::writeBackpressure)
				stalled.push_back(_spectators[i].socket);

	// Disconnect slow clients explicitly at the owner level, after the
	// broadcast loop.  The transport never closes a connection as a side
	// effect of a write, so this cannot reenter the write path.
	for (unsigned int i = 0; i < stalled.size(); i++)
		if (stalled[i]->get_status() == Conn::statConnected)
			stalled[i]->close();

	return *this;
}


void GameServer::heartbeat_players()
{
	_heartbeat = (_heartbeat + 1) % TIMEOUT_HEARTBEAT;

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket != NULL && _players[i].heartbeat == _heartbeat)
		{
#if defined(CHEECH_IOS)
			// In-process players have no network to time out on; keep them.
			if (_players[i].socket->is_local())
				continue;
#endif
			Net::Conn *timed_out = _players[i].socket;
			*this << "CLIENT_MESSAGE " + _players[i].name +
				" (#" + util::to_str(i) + ") has timed out.\n";
			timed_out->close();
			_players[i].socket = NULL;
		}

	*this << "SERVER_HEARTBEAT " + util::to_str(_heartbeat) + "\n";
}


void GameServer::prepare_player(Conn* socket)
{
	unsigned int posn = get_client_posn(socket);

	if (posn)
		*socket << "SET_PLAYER_NUMBER " + util::to_str(posn) + "\n" ;

	*socket << "GAME_SETUP " + util::to_str(_board->get_num_players()) +
		(_board->get_long_jumps_allowed()?" 1":" 0") +
		(_board->get_hop_others_allowed()?" 1":" 0") +
		(_board->get_stop_others_allowed()?" 1":" 0") + "\n" ;

	for (unsigned int i = 1; i <= 6; i++)
	{
		if (_players[i].socket != 0)
			*socket << "PLAYER_ADD " + util::to_str(i) + " "
				+ util::to_str(_players[i].color)
				+ " " + _players[i].name + "\n";
		else
			*socket << "PLAYER_REMOVE " + util::to_str(i) + "\n";
	}

	*socket << "GAME_BOARD";
	for (unsigned int i = 0; i < GameBoard::SIZE; i++)
	{
		GameHole* hole = (*_board)[i];
		if (hole != 0)
			*socket << " " + util::to_str(hole->get_current_player());
	}
	*socket << "\n";
}


void GameServer::attempt_set_player_name(Player *player, Glib::ustring name)
{
	if (!player || !player->socket)
		return;

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket && &_players[i] != player &&
			_players[i].name == name)
		{
			*(player->socket) << "PLAYER_CHOOSE_NAME "
				+ _players[i].name + "\n";
			return;
		}

	player->name = name;
}


void GameServer::attempt_set_player_color(Player *player, int color)
{
	if (!player || !player->socket)
		return;

	if (color < 0 || color > 8)
	{
		*(player->socket) << "CLIENT_MESSAGE Invalid color.\n";
		player->color = 0;
		return;
	}

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket && &_players[i] != player &&
			_players[i].color != 0 &&
			static_cast<int>(_players[i].color) == color)
		{
			*(player->socket) << "PLAYER_CHOOSE_COLOR "
				+ util::to_str(_players[i].color)
				+ " " + _players[i].name + "\n";
			player->color = 0;
			return;
		}

	player->color = color;
}


void GameServer::promote_host_if_needed()
{
	for (unsigned int i = 1; i < _players.size(); ++i)
		if (_players[i].socket && !_players[i].spectator && _players[i].host)
			return;

	for (unsigned int i = 1; i < _players.size(); ++i)
		if (_players[i].socket && !_players[i].spectator)
		{
			_players[i].host = true;
			return;
		}
}


void GameServer::game_turn(unsigned int posn)
{
	if (_num_connected_players < _board->get_num_players())
		posn = 0;

	if (_board->player_finished(posn))
		posn = 0;

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket && _players[i].color == 0)
			posn = 0;

	for (unsigned int i = 1; i < _players.size(); ++i)
		if (_players[i].socket && _players[i].wants_player_ids)
			send_player_ids(_players[i].socket);

	for (unsigned int i = 0; i < _spectators.size(); ++i)
		if (_spectators[i].socket && _spectators[i].wants_player_ids)
			send_player_ids(_spectators[i].socket);

	*this << "GAME_TURN " + util::to_str(posn) + " " +
		util::to_str(get_game_status()) + " " +
		util::to_str(_move_count) + "\n";
}


void GameServer::player_finish(unsigned int posn)
{
	evt_message(_players[posn].name + " (#" + util::to_str(posn)
		+ ") has finished in " + util::to_str(_move_count) + " moves.");
	*this << "PLAYER_FINISH " + util::to_str(posn) + "  " +
		util::to_str(_move_count) + "\n";
}


void GameServer::game_over()
{
	Glib::ustring message = "Game Over!";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";
	evt_game_over();
}


GameServer::GameStatus GameServer::get_game_status()
{
	if (_num_connected_players < _num_players)
		return GameServer::WaitingForPlayers;
	else if (_move_count == 1 && _current_player == 1)
		return GameServer::Start;
	else
	{
		int num_finished = 0;
		for (unsigned int i = 1; i <= _num_players; i++)
			if (_board->player_finished(i))
				num_finished++;

		if (num_finished == 0)
			return GameServer::Playing;
		else if (_move_count < _num_players)
			return GameServer::Won;
		else
			return GameServer::End;
	}

	return GameServer::End;
}


unsigned int GameServer::get_client_posn(Conn* socket)
{
	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket == socket)
			return i;

	return 0;
}


unsigned int GameServer::get_client_posn_from_name(Glib::ustring name)
{
	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].name == name)
			return i;

	return 0;
}


GameServer::Player* GameServer::get_client_player(Conn* socket)
{
	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket == socket)
			return &_players[i];

	for (unsigned int i = 0; i < _spectators.size(); i++)
		if (_spectators[i].socket == socket)
			return &_spectators[i];

	return NULL;
}


void GameServer::add_client(Conn* socket)
{
	socket->evt_data_available.connect(sigc::bind(sigc::mem_fun(*this,
		&GameServer::read_client), socket));

	// Attach the disconnect/error handlers right away so that even a
	// connection that never registers itself gets cleaned up (the old code
	// attached these only in command_PLAYER_ADD/SPECTATOR_ADD, leaking the
	// Conn and its file descriptor for every anonymous connection).
	socket->evt_closed.connect(sigc::bind(sigc::mem_fun(*this,
		&GameServer::remove_client), socket));
	socket->evt_error.connect(sigc::bind(sigc::mem_fun(*this,
		&GameServer::error_client), socket));

	*socket << "HELLO " PROTO_VERSION "\n";

	*socket << "CLIENT_MESSAGE GameServer is version " PROTO_VERSION
		", running a game for " + util::to_str(_board->get_num_players()) +
		" player(s).\n";
}


void GameServer::recount_connected_players()
{
	_num_connected_players = 0;

	for (unsigned int i = 1; i <= 6; i++)
		if (_players[i].socket != NULL)
			++_num_connected_players;
}


void GameServer::remove_client(Conn* socket)
{
	// Never delete the socket here directly: close() emits evt_closed
	// synchronously, so this handler may be running from inside the very
	// Conn being removed.  Always free it on a later main-loop iteration.
	Player *first = get_client_player(socket);

	if (!first)
	{
		// An anonymous connection that never registered.
		socket->delete_later();
		return;
	}

	// Copy these before erasing entries: `first` may become invalid.
	Glib::ustring name = first->name;
	Glib::ustring location = first->location;
	unsigned int removed_players = 0;
	unsigned int removed_spectators = 0;

	// Remove every matching entry, not just the first.  Duplicate
	// registrations must never leave a table entry pointing at a Conn that
	// is about to be freed.
	for (unsigned int i = 1; i <= 6; ++i)
	{
		if (_players[i].socket != socket)
			continue;

		Glib::ustring player_name = _players[i].name;
		Glib::ustring player_location = _players[i].location;
		_players[i].socket = NULL;

		*this << "PLAYER_REMOVE " + util::to_str(i) + "\n";

		Glib::ustring message = "Player " + player_name + " (#"
			+ util::to_str(i) + ") from " + player_location
			+ " has disconnected.";
		evt_message(message);
		*this << "CLIENT_MESSAGE " + message + "\n";
		++removed_players;
	}

	for (std::vector<Player>::iterator it = _spectators.begin();
		it != _spectators.end(); )
	{
		if (it->socket == socket)
		{
			it = _spectators.erase(it);
			++removed_spectators;
		}
		else
			++it;
	}

	socket->delete_later();

	if (removed_spectators > 0)
	{
		Glib::ustring message = "Spectator " + name + " from " + location
			+ " has disconnected.";
		evt_message(message);
		*this << "CLIENT_MESSAGE " + message + "\n";
	}

	if (removed_players > 0)
		recount_connected_players();

	// If the host left, promote the next connected human player.
	promote_host_if_needed();

	if (_num_connected_players == 0 && _board->game_finished())
		restart_game();

	game_turn(_current_player);
}


void GameServer::read_client(Glib::ustring message, Conn* socket)
{
	Glib::ustring command, arguments;

    Glib::ustring::size_type seperator = message.find_first_of(" ");
	if (seperator == Glib::ustring::npos)
		command = message.substr(0, message.length());
	else
	{
		command = message.substr(0, seperator);
		arguments = message.substr(seperator+1, message.length()-seperator-1);
	}

#ifdef DEBUG_SERVER
		cerr << "SERVER RECEIVED : " << message << endl;
#endif

	// A connection is anonymous until it registers itself with PLAYER_ADD or
	// SPECTATOR_ADD.  Every other command assumes a registered player, so
	// refuse them all from unregistered connections (they would otherwise
	// dereference a NULL Player).
	if (command != "PLAYER_ADD" && command != "SPECTATOR_ADD"
		&& get_client_player(socket) == NULL)
			return;

	// A connection may register only once.  Without this guard a client can
	// install the same Conn in several slots, which used to leave dangling
	// table entries after a disconnect.
	if ((command == "PLAYER_ADD" || command == "SPECTATOR_ADD")
		&& get_client_player(socket) != NULL)
	{
		*socket << "CLIENT_MESSAGE Already registered on this connection.\n";
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(*socket,
			&Conn::close), false), 100);
		return;
	}

	if (command == "PLAYER_ADD")
		command_PLAYER_ADD(socket, arguments);
	else if (command == "SPECTATOR_ADD")
		command_SPECTATOR_ADD(socket, arguments);
	else if (command == "REQUEST_PLAYER_IDS")
		command_REQUEST_PLAYER_IDS(socket, arguments);
	else if (command == "PLAYER_CHAT")
		command_PLAYER_CHAT(socket, arguments);
	else if (command == "SERVER_SYNC")
		command_SERVER_SYNC(socket, arguments);
	else if (command == "SERVER_HEARTBEAT")
		command_SERVER_HEARTBEAT(socket, arguments);
	else if (command == "CLIENT_HEARTBEAT")
		command_CLIENT_HEARTBEAT(socket, arguments);
	else if (command == "PLAYER_NAME")
		command_PLAYER_NAME(socket, arguments);
	else if (command == "PLAYER_COLOR")
		command_PLAYER_COLOR(socket, arguments);
	else if (command == "GAME_SHOWMOVE")
		command_GAME_SHOWMOVE(socket, arguments);
	else if (command == "GAME_HIDEMOVE")
		command_GAME_HIDEMOVE(socket, arguments);
	else if (command == "GAME_MAKEMOVE")
		command_GAME_MAKEMOVE(socket, arguments);
	else if (command == "GAME_UNDOMOVE")
		command_GAME_UNDOMOVE(socket, arguments);
	else if (command == "GAME_REDOMOVE")
		command_GAME_REDOMOVE(socket, arguments);
	else if (command == "GAME_RESTART")
		command_GAME_RESTART(socket, arguments);
	else if (command == "GAME_ROTATE")
		command_GAME_ROTATE(socket, arguments);
	else if (command == "GAME_SHUFFLE")
		command_GAME_SHUFFLE(socket, arguments);
	else if (command == "GAME_RECONFIG")
		command_GAME_RECONFIG(socket, arguments);

#ifdef DEBUG_SERVER
	else
		cerr << "* ERROR * " << "GameServer received invalid message : "
			<< message << endl;
#endif
}


void GameServer::error_client(Conn::Error error, Conn* socket)
{
#ifdef DEBUG_SERVER
	Player *player = get_client_player(socket);
	cerr << "* ERROR * " << "Error while communicating with a client "
		<< player->name << "!" << endl;
#endif
}


void GameServer::command_PLAYER_ADD(Conn *socket,
									const Glib::ustring& arguments)
{
	if (_num_connected_players >= _num_players)
	{
		*socket << "CLIENT_MESSAGE "
			<< "Sorry, this Chinese Checkers game is full.\n";
		// Delayed the close so the message can get there first
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(*socket,
			&Conn::close), false), 100);
		return;
	}

	istringstream argStream(std::string(arguments.c_str()));
	int color = 0;
	std::string name;

	argStream >> color;
	std::getline(argStream, name);
	if (argStream.fail())
	{
		*socket << "CLIENT_MESSAGE Bad PLAYER_ADD arguments.\n";
		return;
	}

	Glib::ustring player_name(name);
	util::trim(player_name);
	if (player_name.length() > MAX_NAME_LENGTH)
		player_name = player_name.substr(0, MAX_NAME_LENGTH);

	unsigned int posn = get_client_posn_from_name(player_name);
	// if no player by that name, or that player is already connected,
	if (!posn || _players[posn].socket)
		posn = get_client_posn(NULL);

	if (posn == 0)
	{
		// No free slot despite the connected count (accounting drift); treat
		// it as a full game.
		*socket << "CLIENT_MESSAGE "
			<< "Sorry, this Chinese Checkers game is full.\n";
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(*socket,
			&Conn::close), false), 100);
		return;
	}

	_players[posn] = Player(socket,
							Glib::ustring("Player ") + util::to_str(posn),
							 0, socket->get_host_name(), _heartbeat, false,
							 ++_next_player_id);
	_num_connected_players++;

	if (!player_name.empty())
		attempt_set_player_name(&_players[posn], player_name);

	attempt_set_player_color(&_players[posn], color);

	promote_host_if_needed();

	prepare_player(socket);

	Glib::ustring message = "Server: " + _players[posn].name + " from "
		+  _players[posn].location + " has connected.";
	evt_message(message);

	message = _players[posn].name + " from " +  _players[posn].location
		+ " has connected as player " + util::to_str(posn) + ".\n";
	*this << "CLIENT_MESSAGE " + message;

	*this << "PLAYER_ADD " + util::to_str(posn)
		+ " " + util::to_str(_players[posn].color)
		+ " " + _players[posn].name + "\n";

	game_turn(_current_player);
}


void GameServer::command_SPECTATOR_ADD(Conn *socket,
									   const Glib::ustring& arguments)
{
	if (_spectators.size() >= MAX_SPECTATORS)
	{
		*socket << "CLIENT_MESSAGE Sorry, the spectator limit has been reached.\n";
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(*socket,
			&Conn::close), false), 100);
		return;
	}

	Glib::ustring name = arguments;
	util::trim(name);
	if (name.length() > MAX_NAME_LENGTH)
		name = name.substr(0, MAX_NAME_LENGTH);
	if (name.empty())
		name = "Spectator";

	_spectators.push_back(Player(socket, name, 0, socket->get_host_name(),
						  _heartbeat, true));

	prepare_player(socket);

	Glib::ustring message = _spectators.back().name + " from "
		+  _spectators.back().location + " has connected as a spectator.";
	evt_message(message);
	*this << "CLIENT_MESSAGE " + message + "\n";
	*this << "SPECTATOR_ADD " + name + "\n";

	game_turn(_current_player);
}


void GameServer::command_REQUEST_PLAYER_IDS(Conn *socket,
											const Glib::ustring& arguments)
{
	Player* player = get_client_player(socket);
	if (player)
		player->wants_player_ids = true;
	send_player_ids(socket);
}


void GameServer::send_player_ids(Conn *socket)
{
	for (unsigned int posn = 1; posn < _players.size(); ++posn)
	{
		if (_players[posn].socket)
			*socket << "PLAYER_ID " + util::to_str(posn) + " "
				+ util::to_str(_players[posn].id) + "\n";
	}
	*socket << "PLAYER_ID_END\n";
}


void GameServer::command_PLAYER_CHAT(Conn *socket,
									 const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player)
		return;

	// Cap the length so a single client cannot flood everyone's buffers.
	Glib::ustring chat = arguments;
	if (chat.length() > 512)
		chat = chat.substr(0, 512);

	*this << "PLAYER_CHAT <<" + player->name + ">> " + chat + "\n";
}


void GameServer::command_SERVER_SYNC(Conn *socket,
									 const Glib::ustring& arguments)
{
	prepare_player(socket);
}


void GameServer::command_SERVER_HEARTBEAT(Conn *socket,
										  const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);
	unsigned int heartbeat = 0;

	if (!player || !util::from_str(arguments, heartbeat))
		return;

	player->heartbeat = heartbeat;
}


void GameServer::command_CLIENT_HEARTBEAT(Conn *socket,
										  const Glib::ustring& arguments)
{
	// Do not relay unbounded client data back to the sender.
	if (arguments.length() > 128)
		return;

	*socket << "CLIENT_HEARTBEAT " + arguments + "\n";
}


void GameServer::command_PLAYER_NAME(Conn *socket,
									 const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player)
		return;

	Glib::ustring name = arguments;
	if (name.length() > MAX_NAME_LENGTH)
		name = name.substr(0, MAX_NAME_LENGTH);

	attempt_set_player_name(player, name);

	if (!player->spectator)
		*this << "PLAYER_ADD " + util::to_str(get_client_posn(socket)) + " " +
			util::to_str(player->color) + " " + player->name + "\n";
}


void GameServer::command_PLAYER_COLOR(Conn *socket,
									  const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	int color = 0;
	if (!util::from_str(arguments, color))
	{
		*socket << "CLIENT_MESSAGE Invalid color.\n";
		return;
	}

	attempt_set_player_color(player, color);

	*this << "PLAYER_ADD " + util::to_str(get_client_posn(socket)) + " " +
		util::to_str(player->color) + " " + player->name + "\n";

	if (player->color != 0)
		game_turn(_current_player);
}


void GameServer::command_GAME_SHOWMOVE(Conn *socket,
										const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	if (_num_connected_players >= _board->get_num_players()
		&& get_client_posn(socket) == _current_player)
	{
		// The arguments are relayed to every client, and every client parses
		// them with the same (bounded) move-list parser, so validate them
		// here and relay only a sanitized copy.
		istringstream argStream(std::string(arguments.c_str()));
		int numMoves = 0;

		argStream >> numMoves;
		if (argStream.fail() || numMoves < 0 || numMoves > 64)
			return;

		Glib::ustring relayed = util::to_str(numMoves);
		for (int i = 0; i < numMoves; i++)
		{
			int j;
			argStream >> j;
			if (argStream.fail() || j < 0
				|| j >= static_cast<int>(GameBoard::SIZE)
				|| (*_board)[j] == NULL)
					return;
			relayed += " " + util::to_str(j);
		}

		*this << "GAME_SHOWMOVE " + relayed + "\n";
	}
}


void GameServer::command_GAME_HIDEMOVE(Conn *socket,
										const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	if (_num_connected_players >= _board->get_num_players() &&
		get_client_posn(socket) == _current_player)
			*this << "GAME_HIDEMOVE \n";
}


void GameServer::command_GAME_MAKEMOVE(Conn *socket,
										const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	istringstream argStream(std::string(arguments.c_str()));
	MoveList move_list;
	int numMoves;

	argStream >> numMoves;

	// The move count is client-supplied: bound it before looping, stop at the
	// first failed extraction, and validate every hole index before the board
	// ever sees the list.
	if (argStream.fail() || numMoves < 0 || numMoves > 64)
	{
		*socket << "CLIENT_MESSAGE " << "Invalid move! Try again.\n";
		*this << "GAME_HIDEMOVE \n";
		return;
	}

	for (int i = 0; i < numMoves; i++)
	{
		int j;
		argStream >> j;
		if (argStream.fail())
			break;

		if (j < 0 || j >= static_cast<int>(GameBoard::SIZE)
			|| (*_board)[j] == NULL)
		{
			*socket << "CLIENT_MESSAGE " << "Invalid move! Try again.\n";
			*this << "GAME_HIDEMOVE \n";
			return;
		}

		move_list.push_back(j);
	}

	if (_num_connected_players < _board->get_num_players())
		*socket << "CLIENT_MESSAGE " << "Waiting for more players to join!\n";
	else if (get_client_posn(socket) != _current_player)
		*socket << "CLIENT_MESSAGE " << "It's not your turn yet!\n";
	else if (!(_board->valid_move_list(move_list, true) &&
			(*_board)[move_list.front()]->get_current_player() == _current_player))
	{
		*socket << "CLIENT_MESSAGE " << "Invalid move! Try again.\n";
		*this << "GAME_HIDEMOVE \n";
	}
	else
	{
		_undo_stack.push_back({move_list, _current_player});
		_redo_stack.clear();

		_board->make_move_list(move_list);
		*this << "GAME_MAKEMOVE " + arguments + "\n";

		unsigned int next_player = _board->get_next_player(_current_player);

		if (next_player <= _current_player)
			_move_count++;

		_current_player = next_player;
		game_turn(_current_player);
	}
}


void GameServer::command_GAME_UNDOMOVE(Conn *socket,
										const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	if (_undo_stack.empty())
		return;

	if (_num_connected_players == _board->get_num_players())
	{
		unsigned int requester = get_client_posn(socket);

		// Undo far enough back to take back the requesting player's last move,
		// which also rolls back any computer/remote replies made since.  This
		// means one Undo restores the position just before that player's move
		// instead of only reversing the most recent (possibly automated) move.
		while (!_undo_stack.empty())
		{
			UndoEntry entry = _undo_stack.back();
			unsigned int was_player = _current_player;

			_board->move_peg(entry.move.back(), entry.move.front());
			_redo_stack.push_back(entry);
			_undo_stack.pop_back();

			_current_player = (*_board)[entry.move.front()]->get_current_player();

			*this << "GAME_UNDOMOVE " << util::to_str(entry.move.back()) << " "
				<< util::to_str(entry.move.front()) << "\n";

			if (_current_player >= was_player)
				_move_count--;

			game_turn(_current_player);

			if (requester == 0 || entry.player == requester)
				break;
		}
	}
}


void GameServer::command_GAME_REDOMOVE(Conn *socket,
										const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator)
		return;

	if (_redo_stack.empty())
		return;

	if (_num_connected_players == _board->get_num_players())
	{
		UndoEntry entry = _redo_stack.back();
		unsigned int was_player = _current_player;

		_board->move_peg(entry.move.front(), entry.move.back());
		_undo_stack.push_back(entry);
		_redo_stack.pop_back();

		_current_player = _board->get_next_player(
			(*_board)[entry.move.back()]->get_current_player());

		*this << "GAME_UNDOMOVE " << util::to_str(entry.move.front()) << " "
			<< util::to_str(entry.move.back()) << "\n";

		if (_current_player <= was_player)
			_move_count++;

		game_turn(_current_player);
	}
}


void GameServer::command_GAME_RESTART(Conn *socket,
									  const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator || !player->host)
		return;

	restart_game();
}


void GameServer::command_GAME_ROTATE(Conn *socket,
									  const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator || !player->host)
		return;

	rotate_players();
}


void GameServer::command_GAME_SHUFFLE(Conn *socket,
									  const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator || !player->host)
		return;

	shuffle_players();
}


void GameServer::command_GAME_RECONFIG(Conn *socket,
									   const Glib::ustring& arguments)
{
	Player *player = get_client_player(socket);

	if (!player || player->spectator || !player->host)
		return;

	istringstream argStream(std::string(arguments.c_str()));
	unsigned int num_players = 0;
	int long_jumps = 0, hop_others = 0, stop_others = 0;

	argStream >> num_players >> long_jumps >> hop_others >> stop_others;
	if (argStream.fail())
		return;

	// num_players indexes START_MAP[7][7] and _pegs[6][]; anything outside
	// 1..6 would corrupt memory.
	if (num_players < 1 || num_players > 6)
	{
		*socket << "CLIENT_MESSAGE Invalid player count.\n";
		return;
	}

	// Shrinking below the number of connected players would leave players
	// outside the reconfigured board with no valid seat.
	recount_connected_players();
	if (num_players < _num_connected_players)
	{
		*socket << "CLIENT_MESSAGE Too many players are connected.\n";
		return;
	}

	reconfigure_game(num_players, long_jumps != 0, hop_others != 0,
					 stop_others != 0);
}
