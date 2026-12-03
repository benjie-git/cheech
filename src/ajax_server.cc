/*
 *   The Chinese Checkers AjaxServer listens for the Ajax-based web client
 *   to make requests, and then sends them off the the appropriate
 *   AjaxServerConn.
 *
 *  Copyright (C) 2005-2026 Ben Levitt
 *
 *  SPDX-License-Identifier: MIT
 */

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <locale>
#include <random>
#include <sstream>
#include <string>
#include <sigc++/bind.h>
#include <sigc++/bind_return.h>
#include <glibmm/main.h>
#include <glibmm.h>

#ifdef WIN32
#include <windows.h>
#include <shlwapi.h>
#endif

#include "ajax_server.hh"
#include "utility.hh"
#include "config.h"


#define MAX_AJAX_CLIENTS 64


// Unpredictable session ids: sequential counters let any same-host process
// hijack a web session by guessing the id.
static unsigned int new_session_id()
{
	static std::mt19937 rng(std::random_device{}());

	return (rng() & 0x3FFFFFFF);
}


AjaxServer::AjaxServer()
	:_num_bots(0)
{
	_socket.evt_connection_available.connect(sigc::mem_fun(*this,
		&AjaxServer::connection_open));
}


bool AjaxServer::reserve_bot()
{
	if (_num_bots >= MAX_BOTS_TOTAL)
		return false;

	++_num_bots;
	return true;
}


void AjaxServer::release_bot()
{
	if (_num_bots > 0)
		--_num_bots;
}


AjaxServer::~AjaxServer()
{
	// Disconnect every session's game client: this both frees the clients
	// (via disconnect()'s deferred dispose) and detaches their
	// evt_disconnected handlers so pending disconnect processing can never
	// call into this partly-destroyed object.  disconnect() only mutates
	// _clients through schedule_client_sweep(), whose timer dies with this
	// server, so erasure cannot happen under this loop.
	for (std::list<AjaxServerConn>::iterator i = _clients.begin();
		i != _clients.end(); i++)
		(*i).disconnect();
}


bool AjaxServer::listen(unsigned int ajax_port,
		Glib::ustring cheechd_hostname, unsigned int cheechd_port)
{
	_cheechd_hostname = cheechd_hostname;
	_cheechd_port = cheechd_port;
	return _socket.listen(ajax_port, true);
}


void AjaxServer::connection_open(Net::Conn* socket)
{
	socket->evt_data_available.connect(sigc::bind(sigc::mem_fun(*this,
		&AjaxServer::handle_request), socket));
	socket->evt_closed.connect(sigc::bind(sigc::mem_fun(*this,
		&AjaxServer::connection_closed), socket));
}


void AjaxServer::connection_closed(Net::Conn* socket)
{
	// Tell all the clients that this connection closed.
	// (only the client that is using it will do anything...)
	for (std::list<AjaxServerConn>::iterator i = _clients.begin();
		i != _clients.end(); i++)
			(*i).on_connection_closed(socket);

	socket->delete_later();
}


void AjaxServer::close()
{
	_socket.close();

	for (std::list<AjaxServerConn>::iterator i = _clients.begin();
		i != _clients.end(); i++)
			(*i).disconnect();
}


Glib::ustring AjaxServer::get_cheechd_hostname()
{
	return _cheechd_hostname;
}


unsigned int AjaxServer::get_cheechd_port()
{
	return _cheechd_port;
}


AjaxServerConn* AjaxServer::get_client_by_id(unsigned int id)
{
	for (std::list<AjaxServerConn>::iterator i = _clients.begin();
		i != _clients.end(); i++)
			if ((*i).get_id() == id)
				return &(*i);

	return NULL;
}


void AjaxServer::handle_request(Glib::ustring message, Net::Conn *conn)
{
	// We only care about the first line
	if (conn->get_read_count() > 0)
		return;

	// Refuse absurdly long request lines outright.
	if (message.length() > 4096)
	{
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
			*(conn), &Net::Conn::close), false), 100);
		return;
	}

	Glib::ustring::size_type separator = message.find_first_of(" ");

	// If the first line is not a GET request, disconnect
	if (separator == Glib::ustring::npos || separator == 0 ||
		message.substr(0, separator) != "GET")
	{
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
			*conn, &Net::Conn::close), false), 100);
		return;
	}

	Glib::ustring::size_type separator2 = message.find_first_of(" ", separator+1);

	Glib::ustring resource;
	if (!util::url_decode(
		message.substr(separator+1, (separator2 == Glib::ustring::npos)
			? Glib::ustring::npos : separator2-separator-1), resource))
	{
		(*conn) << "HTTP/1.1 400 Bad Request\r\n"
		           "Content-Type: text/plain; charset=utf-8\r\n"
		           "Content-Length: 16\r\n"
		           "Connection: close\r\n\r\n"
		           "400 Bad Request\n";
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
			*conn, &Net::Conn::close), false), 100);
		return;
	}

	separator = resource.find_first_of("?");
	if (separator == Glib::ustring::npos)
	{
		if (resource == "/")
			resource = "/index.html";

		Glib::ustring filename = conv_filename(resource);

		// Send the requested file or send error; FileSender closes the
		// connection once the response has drained.
		send_file(filename, conn);
	}
	else
	{
		(*conn) << "HTTP/1.0 200 OK\r\n";
		send_content_type("", conn);

		separator = resource.find_first_of("=", separator);
		Glib::ustring request =
			resource.substr(separator+1, resource.length()-separator-1);
		handle_ajax_message(request, conn);
	}
}


Glib::ustring AjaxServer::conv_filename(Glib::ustring f)
{
	Glib::ustring filename;
	unsigned int pos;

	// Reject control characters (e.g. an embedded NUL from a %00 escape)
	// so they can't truncate the path and smuggle a different file.
	for (unsigned int i = 0; i < f.length(); i++)
		if (f[i] < 0x20)
			return "";

	// A caller-provided root (the mobile hosts extract the bundled web client
	// into a directory) or the development-only CHEECH_WEB_ROOT override.
	const char *web_root = std::getenv("CHEECH_WEB_ROOT");

	if (web_root && *web_root)
		filename = Glib::ustring(web_root) + f;
	else
	{
#ifdef WIN32
		char module_path[PATH_MAX];
		char *program_dir;

		GetModuleFileName(NULL, module_path, PATH_MAX);
		PathRemoveFileSpec(module_path);
		program_dir = g_locale_to_utf8(module_path, -1, NULL, NULL, NULL);
		filename = g_strdup_printf("%s\\cheechweb", program_dir) + f;

		while ((pos = filename.find("/", 0)) < filename.size())
			filename.replace(pos, 1, "\\");
#else
		// The macOS bundle launcher points CHEECH_RESOURCES at the app's
		// Resources dir; the make-install layout lives under PACKAGE_DATA_DIR.
		const char *resources = std::getenv("CHEECH_RESOURCES");
		if (resources)
			filename = Glib::ustring(resources) + "/share/cheech/cheechweb" + f;
#ifdef PACKAGE_DATA_DIR
		else
			filename = PACKAGE_DATA_DIR "/" PACKAGE "/cheechweb" + f;
#endif
#endif
	}

	while ((pos = (unsigned int)filename.find("..", 0)) < filename.size())
		filename.replace(pos, 2, "");

	return filename;
}


namespace {

// Sends one file without ever queueing the whole thing.  Each event-loop
// writable notification releases the next chunk, so a slow reader produces
// backpressure rather than a 64 KiB overflow.
class FileSender : public sigc::trackable
{
public:
	FileSender(Net::Conn *conn, const Glib::ustring& path,
			   const std::string& content_type)
		: _conn(conn), _file(path.c_str(), std::ios::binary),
		  _content_type(content_type), _eof(false), _closing(false)
	{
	}

	~FileSender()
	{
		_ready.disconnect();
		_closed.disconnect();
	}

	void start()
	{
		if (!_conn)
		{
			finish();
			return;
		}

		_ready = _conn->evt_write_ready.connect(
			sigc::mem_fun(*this, &FileSender::pump));
		_closed = _conn->evt_closed.connect(
			sigc::mem_fun(*this, &FileSender::connection_closed));

		if (!_file)
		{
			write_error();
			_eof = true;
			maybe_finish();
			return;
		}

		_file.seekg(0, std::ios::end);
		std::streamoff size = _file.tellg();
		_file.seekg(0, std::ios::beg);

		if (size < 0)
		{
			write_error();
			_eof = true;
			maybe_finish();
			return;
		}

		std::ostringstream header;
		header.imbue(std::locale::classic());
		header << "HTTP/1.1 200 OK\r\n";
		header << _content_type;
		header << "Content-Length: " << size << "\r\n";
		header << "Connection: close\r\n\r\n";

		_conn->write(header.str());
		pump();
	}

private:
	void write_error()
	{
		static const std::string error =
			"HTTP/1.1 404 Not Found\r\n"
			"Content-Type: text/plain; charset=utf-8\r\n"
			"Content-Length: 14\r\n"
			"Connection: close\r\n\r\n"
			"404 Not Found\n";

		if (_conn)
			_conn->write(const_cast<gchar *>(error.data()), error.size());
	}

	void pump()
	{
		if (_closing || !_conn)
			return;

		if (_conn->get_status() != Net::Conn::statConnected)
		{
			_conn = NULL;
			finish();
			return;
		}

		char buffer[8192];

		while (_file.good() && _conn->can_accept_write(sizeof(buffer)))
		{
			_file.read(buffer, sizeof(buffer));
			std::streamsize got = _file.gcount();
			if (got <= 0)
				break;

			Net::Conn::WriteResult result =
				_conn->write(buffer, (unsigned long)got);

			if (result == Net::Conn::writeBackpressure)
			{
				_file.seekg(-got, std::ios::cur);
				break;
			}

			if (result == Net::Conn::writeNotConnected)
			{
				_conn = NULL;
				finish();
				return;
			}
		}

		if (!_file.good())
			_eof = true;

		maybe_finish();
	}

	void maybe_finish()
	{
		if (_closing || !_eof || !_conn)
			return;

		if (_conn->has_pending_writes())
			return;

		finish();
	}

	void connection_closed()
	{
		_conn = NULL;
		finish();
	}

	void finish()
	{
		if (_closing)
			return;

		_closing = true;
		_ready.disconnect();
		_closed.disconnect();

		Glib::signal_timeout().connect(sigc::bind_return(
			sigc::mem_fun(*this, &FileSender::dispose), false), 1000);
	}

	void dispose()
	{
		if (_conn && _conn->get_status() == Net::Conn::statConnected)
			_conn->close();

		delete this;
	}

	Net::Conn					*_conn;
	std::ifstream				 _file;
	std::string					 _content_type;
	sigc::connection			 _ready;
	sigc::connection			 _closed;
	bool						 _eof;
	bool						 _closing;
};

} // anonymous namespace


void AjaxServer::send_file(Glib::ustring f, Net::Conn *conn)
{
	// The FileSender closes the connection after the response has actually
	// drained; it owns the file handle and the connection callbacks.
	FileSender *sender = new FileSender(conn, f, content_type_header(f));
	sender->start();
}


void AjaxServer::send_content_type(Glib::ustring f, Net::Conn *conn)
{
	std::string header = content_type_header(f) + "\r\n";
	conn->write(const_cast<gchar *>(header.data()), header.size());
}


std::string AjaxServer::content_type_header(Glib::ustring f)
{
	unsigned int pos = (unsigned int)f.rfind(".");
	Glib::ustring ext = "";

	if (pos < f.size())
		ext = f.substr(pos + 1);

	std::string header = "Cache-Control: no-cache\r\n";

	if (ext == "html" || ext == "htm")
		header += "Content-Type: text/html; charset=utf-8\r\n";
	else if (ext == "txt")
		header += "Content-Type: text/plain; charset=utf-8\r\n";
	else if (ext == "xml")
		header += "Content-Type: text/xml; charset=utf-8\r\n";
	else if (ext == "js" || ext == "mjs")
		header += "Content-Type: text/javascript; charset=utf-8\r\n";
	else if (ext == "css")
		header += "Content-Type: text/css; charset=utf-8\r\n";
	else if (ext == "json" || ext == "webmanifest")
		header += "Content-Type: application/json; charset=utf-8\r\n";
	else if (ext == "svg")
		header += "Content-Type: image/svg+xml\r\n";
	else if (ext == "png")
		header += "Content-Type: image/png\r\n";
	else if (ext == "jpg" || ext == "jpeg")
		header += "Content-Type: image/jpeg\r\n";
	else if (ext == "gif")
		header += "Content-Type: image/gif\r\n";
	else if (ext == "ico")
		header += "Content-Type: image/x-icon\r\n";
	else if (ext == "woff")
		header += "Content-Type: font/woff\r\n";
	else if (ext == "woff2")
		header += "Content-Type: font/woff2\r\n";
	else
		header += "Content-Type: text/html; charset=utf-8\r\n";

	return header;
}


void AjaxServer::handle_ajax_message(Glib::ustring message, Net::Conn *conn)
{
	unsigned int id = 0;
	Glib::ustring command;

	Glib::ustring::size_type seperator = message.find_first_of(" ");

	if (seperator == Glib::ustring::npos)
	{
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
			*(conn), &Net::Conn::close), false), 100);
		return;
	}
	else
	{
		if (!util::from_str(message.substr(0, seperator), id))
		{
			Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
				*(conn), &Net::Conn::close), false), 100);
			return;
		}
		command = message.substr(seperator+1, message.length()-seperator-1);
		util::trim(command);
	}

	AjaxServerConn *client = get_client_by_id(id);
	if (!client)
	{
		if (command.substr(0,4) == "init")
		{
			// Cap the number of concurrent sessions
			if (_clients.size() >= MAX_AJAX_CLIENTS)
			{
				Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
					*(conn), &Net::Conn::close), false), 100);
				return;
			}
			_clients.resize(_clients.size()+1);
			client = &(_clients.back());
			unsigned int id;
			do
				id = new_session_id();
			while (id == 0 || get_client_by_id(id) != NULL);
			client->init(this, id, conn->get_host_name());
		}
		else
		{
			Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
				*(conn), &Net::Conn::close), false), 100);
			return;
		}
	}

	// Make sure this connection comes from the same host that
	// this client started on.
	if (client->get_client_hostname() != conn->get_host_name())
	{
		Glib::signal_timeout().connect(sigc::bind_return(sigc::mem_fun(
			*(conn), &Net::Conn::close), false), 100);
		return;
	}

	client->handle_ajax_message(command, conn);
}


void AjaxServer::on_client_disconnect(AjaxServerConn *client)
{
	client->disconnect();
	schedule_client_sweep();
}


void AjaxServer::schedule_client_sweep()
{
	Glib::signal_timeout().connect(
		sigc::mem_fun(*this, &AjaxServer::sweep_dead_clients), 0);
}


bool AjaxServer::sweep_dead_clients()
{
	// Deferred so we never erase a client while one of its callbacks is
	// still on the stack.
	std::list<AjaxServerConn>::iterator i = _clients.begin();
	while (i != _clients.end())
	{
		if ((*i).is_disconnecting())
			i = _clients.erase(i);
		else
			++i;
	}

	return false;
}
