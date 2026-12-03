/*
 *   Implements a simple socket handling reading, writing, and errors.
 *   To actually listen or connect, use Net::Server or Net::Client subclasses.
 *   Uses the GIO networking library.
 *
 *  Copyright (C) 2005-2026 Ben Levitt
 *
 *  SPDX-License-Identifier: MIT
 */

#include <glibmm/ustring.h>
#include <glibmm/main.h>
#include <memory>
#include <iostream>
#include <vector>

#include "net_conn.hh"

// #define DEBUG_SOCKET 1


using namespace std;


// How long a connection may keep a full write queue before it is closed.
// This is a policy timeout, separate from the write queue size limit.
static const unsigned int WRITE_STALL_TIMEOUT = 30;


static bool
is_line_terminator(char c)
{
	return (c == '\n' || c == '\r' || c == '\0');
}


// Split complete lines out of buffer, leaving any trailing partial line
// behind.  A "\r\n" pair counts as a single terminator.
static void
extract_lines(std::string& buffer, std::vector<std::string>& lines)
{
	size_t start = 0;
	size_t i = 0;

	while (i < buffer.size())
	{
		char c = buffer[i];

		if (is_line_terminator(c))
		{
			// A trailing '\r' may yet be followed by '\n'; wait for it.
			if (c == '\r' && (i + 1) == buffer.size())
				break;

			lines.push_back(buffer.substr(start, i - start));

			size_t next = i + 1;
			if (c == '\r' && next < buffer.size() && buffer[next] == '\n')
				next++;

			start = next;
			i = next;
		}
		else
			i++;
	}

	if (start > 0)
		buffer.erase(0, start);
}


Net::Conn::Conn()
{
	_status = statIdle;
	_read_count = 0;
	_port = 0;
	_local = false;
	_writing = false;
	_write_blocked = false;
}


Net::ConnBuffered::ConnBuffered() : Conn()
{
}


Net::Conn::Conn(const Glib::RefPtr<Gio::SocketConnection>& connection)
{
	_status = statIdle;
	_read_count = 0;
	_port = 0;
	_local = false;
	_writing = false;
	_write_blocked = false;

	adopt(connection);
	_status = statConnected;
	do_read();
}


Net::ConnBuffered::ConnBuffered(const Glib::RefPtr<Gio::SocketConnection>& connection)
	: Conn(connection)
{
}


Net::Conn::~Conn() 
{
	close(); 
}


void
Net::Conn::delete_later()
{
	Glib::signal_timeout().connect(
		sigc::bind_return(sigc::mem_fun(*this, &Net::Conn::dispose), false), 0);
}


void
Net::Conn::dispose()
{
	delete this;
}


void
Net::Conn::adopt(const Glib::RefPtr<Gio::SocketConnection>& connection)
{
	_connection = connection;

	if (!_connection)
		return;

	_input = _connection->get_input_stream();
	_output = _connection->get_output_stream();

	Glib::RefPtr<Gio::Socket> socket = _connection->get_socket();
	if (socket)
		_local = (socket->get_family() == Gio::SocketFamily::UNIX);

	if (_host_name.empty())
	{
		Glib::RefPtr<Gio::SocketAddress> remote = _connection->get_remote_address();
		Glib::RefPtr<Gio::InetSocketAddress> inet =
			std::dynamic_pointer_cast<Gio::InetSocketAddress>(remote);
		if (inet)
		{
			Glib::RefPtr<Gio::InetAddress> address = inet->get_address();
			if (address)
				_host_name = address->to_string();
		}
	}
}


void 
Net::Conn::connect(const Glib::ustring& host, unsigned int port)
{
	close();

	_host_name = host;
	_port = port;

	_client = Gio::SocketClient::create();
	_status = statConnecting;

	_client->connect_to_host_async(host, static_cast<guint16>(port),
		sigc::mem_fun(*this, &Net::Conn::on_connect_finished));
}


void
Net::Conn::on_connect_finished(Glib::RefPtr<Gio::AsyncResult>& result)
{
	if (_status != statConnecting)
		return;

	Glib::RefPtr<Gio::SocketConnection> connection;

	try
	{
		connection = _client->connect_to_host_finish(result);
	}
	catch (const Glib::Error&)
	{
		evt_error(errNoTCPConnection);
		close();
		return;
	}

	_client.reset();
	adopt(connection);

	if (!_connection)
	{
		evt_error(errNoTCPConnection);
		close();
		return;
	}

	_status = statConnected;
	evt_connected();
	do_read();
}


Net::Conn::Status 
Net::Conn::get_status() const 
{
	return _status; 
}


#if defined(CHEECH_IOS)
bool
Net::Conn::is_local() const
{
	return _local;
}
#endif


Glib::ustring 
Net::Conn::get_host_name() const
{
	return _host_name;
}


unsigned int 
Net::Conn::get_port() const
{
	return _port;
}


unsigned int 
Net::Conn::get_read_count() const
{
	return _read_count;
}


bool 
Net::Conn::get_buffered() const
{
	return false;
}


bool 
Net::ConnBuffered::get_buffered() const
{
	return true;
}


void 
Net::Conn::close()
{
	Glib::RefPtr<Gio::SocketConnection> connection = _connection;

	_connection.reset();
	_input.reset();
	_output.reset();
	_client.reset();

	_write_timeout.disconnect();
	_writing = false;
	_write_blocked = false;
	_read_buffer.clear();
	_write_active.clear();
	_write_pending.clear();

	if (connection)
	{
		try
		{
			connection->close();
		}
		catch (const Glib::Error&)
		{
		}
	}
	
	switch (_status)
	{
		case statConnecting:
			_status = statIdle;
			evt_cancelled();
			break;

		case statConnected:
			_status = statIdle;
			evt_closed();
			break;

		case statIdle:
			break;
	}
}


void
Net::Conn::do_read()
{
	if (_input && _status == statConnected)
		_input->read_bytes_async(DEFAULT_PACKET_SIZE,
			sigc::mem_fun(*this, &Net::Conn::on_read_finished));
}


void
Net::Conn::on_read_finished(Glib::RefPtr<Gio::AsyncResult>& result)
{
	if (_status != statConnected || !_input)
		return;

	Glib::RefPtr<Glib::Bytes> bytes;

	try
	{
		bytes = _input->read_bytes_finish(result);
	}
	catch (const Glib::Error&)
	{
		evt_error(errIO);
		close();
		return;
	}

	gsize size = 0;
	const char* data = bytes ? static_cast<const char*>(bytes->get_data(size)) : NULL;

	// A zero-length read means the peer closed the connection.
	if (!data || size == 0)
	{
		close();
		return;
	}

	_read_buffer.append(data, size);

	// A peer that floods us with data that never forms a complete line (or
	// just an enormous line) must not be allowed to exhaust memory.
	if (_read_buffer.size() > MAX_BUFFER_SIZE)
	{
		evt_error(errIO);
		close();
		return;
	}

	handle_data();

	if (_status == statConnected)
		do_read();
}


void
Net::Conn::handle_data()
{
	std::vector<std::string> lines;

	if (get_buffered())
		extract_lines(_read_buffer, lines);
	else if (!_read_buffer.empty())
	{
		lines.push_back(_read_buffer);
		_read_buffer.clear();
	}

	for (size_t i = 0; i < lines.size(); i++)
	{
		if (_status != statConnected)
			return;

		// Glib::ustring assumes valid UTF-8.  Reject invalid bytes before
		// they reach the game or web protocol handlers (and never log the
		// payload itself).
		if (!g_utf8_validate(lines[i].data(), lines[i].size(), NULL))
		{
			evt_error(errIO);
			close();
			return;
		}

		evt_data_available(Glib::ustring(lines[i]));
		_read_count++;
	}
}


Net::Conn&
Net::Conn::operator<<(const Glib::ustring &data)
{
	write(data);
	return *this;
}


Net::Conn::WriteResult
Net::Conn::write(const Glib::ustring& data)
{
	return write(const_cast<gchar *>(data.c_str()), data.length());
}


Net::Conn::WriteResult
Net::Conn::write(gchar *data, unsigned long count)
{
	if (_status != statConnected)
		return writeNotConnected;

	if (_write_blocked)
		return writeBackpressure;

	// A peer that stops reading its socket must not be able to make us
	// buffer data without limit.  Treat this as backpressure: the owner of
	// the connection decides whether to retry, drop data, or disconnect.
	const unsigned long queued = static_cast<unsigned long>(
		_write_active.size() + _write_pending.size());
	if (queued > MAX_BUFFER_SIZE || count > MAX_BUFFER_SIZE - queued)
	{
		_write_blocked = true;
		_write_timeout.disconnect();
		_write_timeout = Glib::signal_timeout().connect(
			sigc::mem_fun(*this, &Net::Conn::on_write_timeout),
			WRITE_STALL_TIMEOUT * 1000);
		return writeBackpressure;
	}

	_write_pending.append(data, count);
	flush();
	return writeOk;
}


bool
Net::Conn::is_write_blocked() const
{
	return _write_blocked;
}


bool
Net::Conn::has_pending_writes() const
{
	return _writing || !_write_active.empty() || !_write_pending.empty();
}


bool
Net::Conn::can_accept_write(unsigned long count) const
{
	const unsigned long queued = static_cast<unsigned long>(
		_write_active.size() + _write_pending.size());

	return _status == statConnected && !_write_blocked &&
		queued <= MAX_BUFFER_SIZE &&
		count <= MAX_BUFFER_SIZE - queued;
}


bool
Net::Conn::on_write_timeout()
{
	if (_write_blocked && _status == statConnected)
		close();

	return false;
}


void
Net::Conn::flush()
{
	if (_writing || _write_pending.empty() || _status != statConnected || !_output)
		return;

	// Swap the pending data into the active buffer so the pointer passed to
	// the async write remains stable until the write completes.
	_write_active.swap(_write_pending);
	_writing = true;

	_output->write_async(_write_active.data(), _write_active.size(),
		sigc::mem_fun(*this, &Net::Conn::on_write_finished));
}


void
Net::Conn::on_write_finished(Glib::RefPtr<Gio::AsyncResult>& result)
{
	if (_status != statConnected || !_output)
	{
		_writing = false;
		_write_active.clear();
		return;
	}

	gssize written = 0;

	try
	{
		written = _output->write_finish(result);
	}
	catch (const Glib::Error&)
	{
		_writing = false;
		_write_active.clear();
		evt_error(errIO);
		close();
		return;
	}

	_writing = false;

	const size_t requested = _write_active.size();
	if (written < 0)
		written = 0;

	if (static_cast<size_t>(written) < requested)
		_write_pending.insert(0, _write_active.data() + written,
			requested - static_cast<size_t>(written));

	_write_active.clear();
	flush();
	check_write_queue();
}


void
Net::Conn::check_write_queue()
{
	if (_writing || !_write_active.empty() || !_write_pending.empty())
		return;

	if (_write_blocked)
	{
		_write_blocked = false;
		_write_timeout.disconnect();
	}

	// Always notify now that the queue is empty: file transfers use this to
	// pace the next chunk instead of filling the buffer in one loop.
	evt_write_ready();
}
