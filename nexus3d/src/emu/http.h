// license:BSD-3-Clause
// copyright-holders:Miodrag Milanovic
/***************************************************************************

    http.h

    HTTP server handling -- libretro core stand-in. A core has no HTTP
    server; this keeps the API the framework compiles against (machine.cpp
    registers one handler) and nothing else, so asio and the server
    implementation stay out of the binary.

***************************************************************************/
#pragma once

#ifndef MAME_EMU_HTTP_H
#define MAME_EMU_HTTP_H

#include <functional>
#include <list>
#include <memory>
#include <string>

class http_manager
{
	DISABLE_COPYING(http_manager);
public:
	struct http_request
	{
		virtual const std::string get_resource() = 0;
		virtual const std::string get_path() = 0;
		virtual const std::string get_query() = 0;
		virtual const std::string get_fragment() = 0;
		virtual const std::string get_header(const std::string &header_name) = 0;
		virtual const std::list<std::string> get_headers(const std::string &header_name) = 0;
		virtual const std::string get_body() = 0;
	};
	typedef std::shared_ptr<http_request> http_request_ptr;

	struct http_response
	{
		virtual void set_status(int status) = 0;
		virtual void set_content_type(const std::string &type) = 0;
		virtual void set_body(const std::string &body) = 0;
		virtual void append_body(const std::string &body) = 0;
	};
	typedef std::shared_ptr<http_response> http_response_ptr;

	typedef std::function<void(http_request_ptr, http_response_ptr)> http_handler;

	http_manager(bool active, short port, const char *root) { }
	virtual ~http_manager() { }

	void clear() { }
	void add_http_handler(const std::string &path, http_handler handler) { }
	void remove_http_handler(const std::string &path) { }
	bool is_active() { return false; }
};

#endif // MAME_EMU_HTTP_H
