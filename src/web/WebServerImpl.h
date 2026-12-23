#ifndef WEBSERVERIMPL_H
#define WEBSERVERIMPL_H

// Shared by the files that make up WebServer, and by nothing else. Has to be
// their first include, because on Windows httplib.h must pull in winsock2.h
// before anything else gets the chance to include windows.h.
#include <httplib.h>

#include "WebServer.h"

#include <nlohmann/json.hpp>

#include <string>

struct WebServer::Impl
{
	httplib::Server Server;
};

namespace Web
{
	// Thrown by a handler to answer with a message meant for the user.
	struct ApiError
	{
		int Status;
		std::string Message;
	};

	void Send(httplib::Response& res, nlohmann::json const& body, int status = 200);

	// Turns exceptions into answers.
	httplib::Server::Handler Guarded(httplib::Server::Handler handler);

	void Require(bool ok, std::string message, int status = 400);

	// Replaces a file in one step, so losing power cannot leave half of one.
	[[nodiscard]] bool WriteFile(std::filesystem::path const& target, std::string const& content, bool ownerOnly = false);

	[[nodiscard]] std::string Dump(nlohmann::json const& doc, int indent = 4);
}

#endif
