
#include <scripting/gs2/GS2Socket.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <format>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <Server.h>
#include <scripting/gs2/GS2ServerHost.h>
#include <utilities/Log.h>

namespace preagonal::gs2
{

using gs2vm::lower;
using gs2vm::num;
using gs2vm::text;
using gs2vm::Value;

namespace
{

constexpr size_t ReadPerFrame = 64 * 1024;
constexpr int AcceptPerFrame = 16;

struct SocketObject;
std::vector<std::weak_ptr<SocketObject>> g_sockets;

std::string peerText(const sockaddr_in& a)
{
	char buf[INET_ADDRSTRLEN] = {};
	inet_ntop(AF_INET, &a.sin_addr, buf, sizeof buf);
	return buf;
}

void setNonBlocking(int fd)
{
	const int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

struct SocketObject : gs2vm::ThisObject
{
	GS2ServerHost* gs2host = nullptr;
	int fd = -1;
	bool udp = false;
	bool listening = false;
	bool connecting = false;
	bool connected = false;
	std::string address;
	std::string ipaddress;
	int port = 0;
	std::string error;
	std::string data;
	std::string out;
	std::string delimiter;
	bool enablessl = false;
	std::string sslcertfile, sslkeyfile;
	std::weak_ptr<SocketObject> parent;
	std::vector<std::shared_ptr<SocketObject>> clients;
	struct Event { std::string name; std::vector<Value> args; };
	std::vector<Event> queue;

	~SocketObject() override { closeFd(); }

	std::string objType() const override { return "TSocket"; }

	void closeFd()
	{
		if (fd >= 0) ::close(fd);
		fd = -1;
		listening = connecting = connected = false;
	}

	void fail(const std::string& event, const std::string& why)
	{
		error = why;
		queue.push_back({event, {}});
	}

	void fire(const std::string& name, std::vector<Value> args)
	{
		if (dead) return;
		std::shared_ptr<gs2vm::Object> keep;
		try { keep = shared_from_this(); } catch (const std::bad_weak_ptr&) { return; }
		if (auto* inst = ensureInstance(); inst && !inst->dead) inst->fireEvent(name, args, {});
		std::string ev = "on" + name;
		if (!ev.empty()) ev[2] = static_cast<char>(std::toupper(static_cast<unsigned char>(ev[2])));
		gs2host->notifyCatchers(keep, ev, args, {});
		if (!staticName.empty()) gs2host->wake(staticName, ev);
	}

	static const std::vector<std::string>& propertyNames()
	{
		static const std::vector<std::string> names = {"address", "clients", "data", "enablessl", "error", "ipaddress", "isconnected",
			"outdatalength", "packagedelimiter", "parent", "port", "sslcertfile", "sslkeyfile"};
		return names;
	}

	bool has(const std::string& name) override
	{
		const auto low = lower(name);
		return std::ranges::find(propertyNames(), low) != propertyNames().end() || ThisObject::has(name);
	}

	bool isProperty(const std::string& name) override
	{
		return std::ranges::find(propertyNames(), lower(name)) != propertyNames().end() || ThisObject::isProperty(name);
	}

	Value get(const std::string& name) override
	{
		const auto low = lower(name);
		if (low == "address") return Value(address);
		if (low == "data") return Value(data);
		if (low == "enablessl") return Value::boolean(enablessl);
		if (low == "error") return Value(error);
		if (low == "ipaddress") return Value(ipaddress);
		if (low == "isconnected") return Value::boolean(connected || listening);
		if (low == "outdatalength") return Value(out.size());
		if (low == "packagedelimiter") return Value(delimiter);
		if (low == "parent") { if (auto p = parent.lock(); p) return Value(gs2vm::ObjectPtr(p)); return {}; }
		if (low == "port") return Value(port);
		if (low == "sslcertfile") return Value(sslcertfile);
		if (low == "sslkeyfile") return Value(sslkeyfile);
		if (low == "clients")
		{
			std::vector<Value> list;
			for (auto& c : clients) list.emplace_back(gs2vm::ObjectPtr(c));
			return Value(gs2vm::makeArray(std::move(list)));
		}
		return ThisObject::get(name);
	}

	void set(const std::string& name, const Value& value) override
	{
		const auto low = lower(name);
		if (low == "address" || low == "clients" || low == "error" || low == "ipaddress" || low == "isconnected" || low == "outdatalength"
			|| low == "parent" || low == "port")
			return;
		if (low == "data") { data = text(value); return; }
		if (low == "enablessl") { enablessl = gs2vm::truth(value); return; }
		if (low == "sslcertfile") { sslcertfile = text(value); return; }
		if (low == "sslkeyfile") { sslkeyfile = text(value); return; }
		if (low == "packagedelimiter")
		{
			delimiter = text(value);
			splitPackages();
			return;
		}
		ThisObject::set(name, value);
	}

	void splitPackages()
	{
		if (delimiter.empty()) return;
		for (size_t at; (at = data.find(delimiter)) != std::string::npos;)
		{
			std::string package = data.substr(0, at);
			data.erase(0, at + delimiter.size());
			fire("receivedatapackage", {Value(package)});
		}
	}

	bool call(gs2vm::Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override
	{
		const auto low = lower(name);
		auto arg = [&](size_t i) { return i < args.size() ? args[i] : Value{}; };
		if (low == "bind") { bind(static_cast<int>(num(arg(0))), gs2vm::truth(arg(1))); out = {}; return true; }
		if (low == "connect") { connect(th, text(arg(0)), static_cast<int>(num(arg(1)))); out = {}; return true; }
		if (low == "send") { send(text(arg(0))); out = {}; return true; }
		if (low == "sendudp") { sendudp(text(arg(0)), text(arg(1)), static_cast<int>(num(arg(2)))); out = {}; return true; }
		if (low == "close") { closeByScript(); out = {}; return true; }
		return ThisObject::call(th, name, args, out);
	}

	void bind(int wantPort, bool wantUdp)
	{
		if (listening) return;
		closeFd();
		error.clear();
		if (!gs2host->server()->getSettings().get<bool>("gs2_socketbind").value_or(false))
		{
			const auto msg = std::format("GS2 server script '{}': TSocket.bind({}) refused, listening is off on this server (serveroption gs2_socketbind)",
				staticName.empty() ? std::string{"TSocket"} : staticName, wantPort);
			log::printLine(log::script, "{}", msg);
			gs2host->server()->sendToNC(msg);
			fail("bindfailed", "binding sockets is not allowed on this server");
			return;
		}
		if (wantPort < 0 || wantPort > 65535) { fail("bindfailed", "wrong port"); return; }
		fd = ::socket(AF_INET, wantUdp ? SOCK_DGRAM : SOCK_STREAM, 0);
		if (fd < 0) { fail("bindfailed", std::strerror(errno)); return; }
		const int yes = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		a.sin_port = htons(static_cast<uint16_t>(wantPort));
		if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || (!wantUdp && ::listen(fd, 16) != 0))
		{
			const std::string why = std::strerror(errno);
			closeFd();
			fail("bindfailed", why);
			return;
		}
		setNonBlocking(fd);
		socklen_t len = sizeof a;
		getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
		port = ntohs(a.sin_port);
		ipaddress = peerText(a);
		udp = wantUdp;
		listening = true;
		queue.push_back({"bind", {}});
	}

	void connect(gs2vm::Thread& th, const std::string& hostName, int wantPort)
	{
		closeFd();
		error.clear();
		address = hostName;
		port = wantPort;
		udp = false;
		if (enablessl)
		{
			if (th.instance) gs2host->unknown(*th.instance, "TSocket.enablessl (SSL)");
			fail("connectfailed", "SSL is not supported by this server");
			return;
		}
		if (wantPort <= 0 || wantPort > 65535) { fail("connectfailed", "wrong port"); return; }
		addrinfo hints{};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		addrinfo* res = nullptr;
		if (getaddrinfo(hostName.c_str(), nullptr, &hints, &res) != 0 || res == nullptr)
		{
			if (res) freeaddrinfo(res);
			fail("connectfailed", "host not found");
			return;
		}
		sockaddr_in a = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
		freeaddrinfo(res);
		a.sin_port = htons(static_cast<uint16_t>(wantPort));
		ipaddress = peerText(a);
		fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) { fail("connectfailed", std::strerror(errno)); return; }
		setNonBlocking(fd);
		if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) { connected = true; queue.push_back({"connect", {}}); return; }
		if (errno != EINPROGRESS) { const std::string why = std::strerror(errno); closeFd(); fail("connectfailed", why); return; }
		connecting = true;
	}

	void send(const std::string& bytes)
	{
		if (!connected) { error = "not connected"; return; }
		out += bytes;
		flush();
	}

	void sendudp(const std::string& bytes, const std::string& ip, int toPort)
	{
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(static_cast<uint16_t>(toPort));
		if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) { error = "the host must be an ip address"; return; }
		if (fd < 0 || !udp)
		{
			closeFd();
			fd = ::socket(AF_INET, SOCK_DGRAM, 0);
			if (fd < 0) { error = std::strerror(errno); return; }
			setNonBlocking(fd);
			udp = true;
		}
		if (::sendto(fd, bytes.data(), bytes.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) error = std::strerror(errno);
	}

	void flush()
	{
		while (fd >= 0 && connected && !out.empty())
		{
			const auto n = ::send(fd, out.data(), out.size(), MSG_NOSIGNAL);
			if (n > 0) { out.erase(0, static_cast<size_t>(n)); continue; }
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
			lost(n < 0 ? std::strerror(errno) : "connection closed");
			return;
		}
	}

	void detachFromParent()
	{
		if (auto p = parent.lock(); p)
			std::erase_if(p->clients, [this](const auto& c) { return c.get() == this; });
	}

	void lost(const std::string& why)
	{
		closeFd();
		if (!why.empty() && why != "connection closed") error = why;
		queue.push_back({"close", {}});
	}

	void closeByScript()
	{
		closeFd();
		out.clear();
		detachFromParent();
	}

	void poll(std::vector<std::shared_ptr<SocketObject>>& born)
	{
		if (fd >= 0 && connecting)
		{
			int err = 0;
			socklen_t len = sizeof err;
			sockaddr_in a{};
			socklen_t alen = sizeof a;
			if (getpeername(fd, reinterpret_cast<sockaddr*>(&a), &alen) == 0) { connecting = false; connected = true; queue.push_back({"connect", {}}); }
			else
			{
				getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
				if (err != 0 && err != EINPROGRESS && err != EALREADY) { closeFd(); fail("connectfailed", std::strerror(err)); }
			}
		}
		if (fd >= 0 && listening && !udp)
		{
			for (int i = 0; i < AcceptPerFrame; ++i)
			{
				sockaddr_in a{};
				socklen_t len = sizeof a;
				const int c = ::accept(fd, reinterpret_cast<sockaddr*>(&a), &len);
				if (c < 0) break;
				setNonBlocking(c);
				auto child = std::make_shared<SocketObject>();
				child->gs2host = gs2host;
				child->host = host;
				child->type = "TSocket";
				child->fd = c;
				child->connected = true;
				child->ipaddress = peerText(a);
				child->address = child->ipaddress;
				child->port = ntohs(a.sin_port);
				child->staticName = std::format("{}:{}:{}", staticName.empty() ? std::string{"TSocket"} : staticName, child->ipaddress, child->port);
				child->parent = std::static_pointer_cast<SocketObject>(shared_from_this());
				clients.push_back(child);
				born.push_back(child);
				queue.push_back({"newclient", {Value(gs2vm::ObjectPtr(child))}});
			}
		}
		if (fd >= 0 && listening && udp)
		{
			char buf[65536];
			for (size_t total = 0; total < ReadPerFrame;)
			{
				sockaddr_in a{};
				socklen_t len = sizeof a;
				const auto n = ::recvfrom(fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&a), &len);
				if (n < 0) break;
				total += static_cast<size_t>(n);
				queue.push_back({"receiveudpdata", {Value(std::string(buf, static_cast<size_t>(n))), Value(peerText(a)), Value(ntohs(a.sin_port))}});
			}
		}
		if (fd >= 0 && connected)
		{
			flush();
			char buf[16384];
			for (size_t total = 0; fd >= 0 && total < ReadPerFrame;)
			{
				const auto n = ::recv(fd, buf, sizeof buf, 0);
				if (n > 0)
				{
					total += static_cast<size_t>(n);
					std::string chunk(buf, static_cast<size_t>(n));
					if (data.size() + chunk.size() > gs2vm::MaxString) { lost("incoming data is larger than a GS2 string"); break; }
					data += chunk;
					queue.push_back({"receivedata", {Value(chunk)}});
					continue;
				}
				if (n == 0) { lost("connection closed"); break; }
				if (errno != EAGAIN && errno != EWOULDBLOCK) lost(std::strerror(errno));
				break;
			}
		}
	}

	void fireQueued()
	{
		auto events = std::move(queue);
		queue.clear();
		for (auto& e : events)
		{
			fire(e.name, e.args);
			if (e.name == "receivedata") splitPackages();
			if (e.name == "close") detachFromParent();
		}
	}
};


constexpr int HttpTimeoutSeconds = 30;
constexpr int HttpMaxInFlight = 32;
std::atomic<int> g_httpInFlight{0};

struct HttpJob
{
	std::string url, host, path;
	int port = 80;
	std::atomic<bool> done{false};
	bool ok = false;
	std::string error;
	int returncode = 0;
	std::string returnmessage;
	std::vector<std::pair<std::string, std::string>> headers;
	std::string body;

	std::string header(const std::string& low) const
	{
		for (const auto& [k, v] : headers)
			if (k == low) return v;
		return {};
	}
};

std::string trim(std::string s)
{
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
	size_t i = 0;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
	return s.substr(i);
}

bool splitUrl(const std::string& url, HttpJob& job)
{
	std::string rest = url;
	const auto low = lower(url);
	if (low.starts_with("https://")) { job.error = "https is not supported by this server"; return false; }
	if (low.starts_with("http://")) rest = url.substr(7);
	else if (low.find("://") != std::string::npos) { job.error = "only http:// addresses are supported"; return false; }
	const auto slash = rest.find('/');
	std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
	job.path = slash == std::string::npos ? "/" : rest.substr(slash);
	if (const auto colon = hostport.rfind(':'); colon != std::string::npos)
	{
		job.port = std::atoi(hostport.c_str() + colon + 1);
		hostport.resize(colon);
	}
	job.host = hostport;
	if (job.host.empty() || job.port <= 0 || job.port > 65535) { job.error = "bad address"; return false; }
	return true;
}

std::string dechunk(const std::string& in)
{
	std::string out;
	size_t at = 0;
	while (at < in.size())
	{
		const auto eol = in.find("\r\n", at);
		if (eol == std::string::npos) break;
		const size_t n = std::strtoul(in.substr(at, eol - at).c_str(), nullptr, 16);
		at = eol + 2;
		if (n == 0 || at + n > in.size()) break;
		out.append(in, at, n);
		at += n + 2;
	}
	return out;
}

void runHttpJob(std::shared_ptr<HttpJob> job)
{
	auto finish = [&](bool ok, const std::string& why) {
		job->ok = ok;
		if (!ok) job->error = why;
		g_httpInFlight.fetch_sub(1);
		job->done.store(true, std::memory_order_release);
	};
	addrinfo hints{};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* res = nullptr;
	if (getaddrinfo(job->host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr)
	{
		if (res) freeaddrinfo(res);
		finish(false, "host not found");
		return;
	}
	sockaddr_in a = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
	freeaddrinfo(res);
	a.sin_port = htons(static_cast<uint16_t>(job->port));
	const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) { finish(false, std::strerror(errno)); return; }
	timeval tv{HttpTimeoutSeconds, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0)
	{
		const std::string why = std::strerror(errno);
		::close(fd);
		finish(false, why);
		return;
	}
	const std::string hostHeader = job->port == 80 ? job->host : std::format("{}:{}", job->host, job->port);
	const std::string request = std::format("GET {} HTTP/1.0\r\nHost: {}\r\nUser-Agent: gs2emu\r\nAccept: */*\r\nConnection: close\r\n\r\n", job->path, hostHeader);
	for (size_t sent = 0; sent < request.size();)
	{
		const auto n = ::send(fd, request.data() + sent, request.size() - sent, MSG_NOSIGNAL);
		if (n <= 0) { ::close(fd); finish(false, "could not send the request"); return; }
		sent += static_cast<size_t>(n);
	}
	std::string reply;
	char buf[16384];
	for (;;)
	{
		const auto n = ::recv(fd, buf, sizeof buf, 0);
		if (n == 0) break;
		if (n < 0) { ::close(fd); finish(false, errno == EAGAIN || errno == EWOULDBLOCK ? "timed out" : std::strerror(errno)); return; }
		reply.append(buf, static_cast<size_t>(n));
		if (reply.size() > gs2vm::MaxString + 65536) { ::close(fd); finish(false, "the answer is larger than a GS2 string"); return; }
	}
	::close(fd);
	auto headEnd = reply.find("\r\n\r\n");
	size_t bodyAt = headEnd == std::string::npos ? std::string::npos : headEnd + 4;
	if (headEnd == std::string::npos) { headEnd = reply.find("\n\n"); bodyAt = headEnd == std::string::npos ? std::string::npos : headEnd + 2; }
	if (headEnd == std::string::npos) { finish(false, "no HTTP answer"); return; }
	std::vector<std::string> lines;
	for (size_t at = 0; at < headEnd;)
	{
		auto eol = reply.find('\n', at);
		if (eol == std::string::npos || eol > headEnd) eol = headEnd;
		lines.push_back(trim(reply.substr(at, eol - at)));
		at = eol + 1;
	}
	if (lines.empty() || !lower(lines[0]).starts_with("http/")) { finish(false, "no HTTP answer"); return; }
	{
		std::istringstream status(lines[0]);
		std::string version;
		status >> version >> job->returncode >> job->returnmessage;
	}
	for (size_t i = 1; i < lines.size(); ++i)
		if (const auto colon = lines[i].find(':'); colon != std::string::npos)
			job->headers.emplace_back(lower(trim(lines[i].substr(0, colon))), trim(lines[i].substr(colon + 1)));
	job->body = reply.substr(bodyAt);
	if (lower(job->header("transfer-encoding")).find("chunked") != std::string::npos) job->body = dechunk(job->body);
	if (job->body.size() > gs2vm::MaxString) job->body.resize(gs2vm::MaxString);
	finish(true, {});
}

struct HttpRequestObject : gs2vm::ThisObject
{
	GS2ServerHost* gs2host = nullptr;
	std::shared_ptr<HttpJob> job;
	bool finished = false;
	bool allowredirectext = true;
	std::string reportedBy;

	std::string objType() const override { return "THTTPRequest"; }

	static const std::vector<std::string>& propertyNames()
	{
		static const std::vector<std::string> names = {"address", "allowredirectext", "contentlanguage", "contentlength", "contenttype", "data",
			"downloadcomplete", "file", "fulldata", "lastmodified", "location", "port", "returncode", "returnmessage", "server", "url"};
		return names;
	}
	bool has(const std::string& name) override
	{
		return std::ranges::find(propertyNames(), lower(name)) != propertyNames().end() || ThisObject::has(name);
	}
	bool isProperty(const std::string& name) override
	{
		return std::ranges::find(propertyNames(), lower(name)) != propertyNames().end() || ThisObject::isProperty(name);
	}

	Value get(const std::string& name) override
	{
		const auto low = lower(name);
		if (low == "address") return Value(job->host);
		if (low == "port") return Value(job->port);
		if (low == "url") return Value(job->url);
		if (low == "allowredirectext") return Value::boolean(allowredirectext);
		if (low == "file") return Value(std::string{});
		if (low == "downloadcomplete") return Value::boolean(finished && job->ok);
		if (!finished)
		{
			if (std::ranges::find(propertyNames(), low) != propertyNames().end()) return low == "returncode" || low == "contentlength" ? Value(0) : Value(std::string{});
			return ThisObject::get(name);
		}
		if (low == "returncode") return Value(job->returncode);
		if (low == "returnmessage") return Value(job->returnmessage);
		if (low == "fulldata") return Value(job->body);
		if (low == "contenttype") return Value(job->header("content-type"));
		if (low == "contentlanguage") return Value(job->header("content-language"));
		if (low == "lastmodified") return Value(job->header("last-modified"));
		if (low == "location") return Value(job->header("location"));
		if (low == "server") return Value(job->header("server"));
		if (low == "contentlength")
		{
			const auto h = job->header("content-length");
			return h.empty() ? Value(job->body.size()) : Value(std::atoi(h.c_str()));
		}
		if (low == "data")
		{
			std::vector<Value> lines;
			for (size_t at = 0;;)
			{
				const auto eol = job->body.find('\n', at);
				std::string line = job->body.substr(at, eol == std::string::npos ? std::string::npos : eol - at);
				if (!line.empty() && line.back() == '\r') line.pop_back();
				lines.emplace_back(std::move(line));
				if (eol == std::string::npos) break;
				at = eol + 1;
			}
			return Value(gs2vm::makeArray(std::move(lines)));
		}
		return ThisObject::get(name);
	}

	void set(const std::string& name, const Value& value) override
	{
		const auto low = lower(name);
		if (low == "allowredirectext") { allowredirectext = gs2vm::truth(value); return; }
		if (std::ranges::find(propertyNames(), low) != propertyNames().end()) return;
		ThisObject::set(name, value);
	}

	void fire(const std::string& name)
	{
		std::shared_ptr<gs2vm::Object> keep;
		try { keep = shared_from_this(); } catch (const std::bad_weak_ptr&) { return; }
		if (instance != nullptr && !instance->dead) instance->fireEvent(name, {}, {});
		gs2host->notifyCatchers(keep, "onReceiveData", {}, {});
		gs2host->wake(staticName, "onReceiveData");
	}
};

std::vector<std::weak_ptr<HttpRequestObject>> g_requests;

}

gs2vm::ObjectPtr makeSocket(GS2ServerHost* host, const std::vector<Value>& args)
{
	auto s = std::make_shared<SocketObject>();
	s->gs2host = host;
	s->host = host;
	s->type = "TSocket";
	if (!args.empty() && !args[0].isNull())
	{
		s->staticName = text(args[0]);
		s->DictObject::set("name", args[0]);
	}
	g_sockets.push_back(s);
	return s;
}

void pollSockets(GS2ServerHost* host)
{
	std::vector<std::shared_ptr<SocketObject>> live;
	for (size_t i = 0; i < g_sockets.size();)
	{
		auto s = g_sockets[i].lock();
		if (!s || s->dead) { g_sockets.erase(g_sockets.begin() + static_cast<ptrdiff_t>(i)); continue; }
		if (s->gs2host == host) live.push_back(std::move(s));
		++i;
	}
	std::vector<std::shared_ptr<SocketObject>> born;
	for (auto& s : live) s->poll(born);
	for (auto& c : born) g_sockets.push_back(c);
	for (auto& s : live) s->fireQueued();
	pollRequests(host);
}

gs2vm::ObjectPtr makeHttpRequest(GS2ServerHost* host, const std::string& url, const std::string& who)
{
	auto r = std::make_shared<HttpRequestObject>();
	r->gs2host = host;
	r->host = host;
	r->type = "THTTPRequest";
	r->reportedBy = who;
	r->job = std::make_shared<HttpJob>();
	r->job->url = url;
	const bool parsed = splitUrl(url, *r->job);
	r->staticName = std::format("HTTP_{}_{}_{}", r->job->host, r->job->port, r->job->path);
	r->DictObject::set("name", Value(r->staticName));
	g_requests.push_back(r);
	if (!parsed) { r->job->done.store(true, std::memory_order_release); return r; }
	if (g_httpInFlight.fetch_add(1) >= HttpMaxInFlight)
	{
		g_httpInFlight.fetch_sub(1);
		r->job->error = "too many requests in progress";
		r->job->done.store(true, std::memory_order_release);
		return r;
	}
	std::thread(runHttpJob, r->job).detach();
	return r;
}

void pollRequests(GS2ServerHost* host)
{
	std::vector<std::shared_ptr<HttpRequestObject>> due;
	for (size_t i = 0; i < g_requests.size();)
	{
		auto r = g_requests[i].lock();
		if (!r || r->dead) { g_requests.erase(g_requests.begin() + static_cast<ptrdiff_t>(i)); continue; }
		if (r->gs2host == host && !r->finished && r->job->done.load(std::memory_order_acquire)) due.push_back(std::move(r));
		++i;
	}
	for (auto& r : due)
	{
		r->finished = true;
		std::erase_if(g_requests, [&](const auto& w) { return w.lock() == r; });
		if (r->job->ok) { r->fire("receivedata"); continue; }
		const auto msg = std::format("GS2 server script '{}': requesturl to {}:{} failed: {}", r->reportedBy, r->job->host.empty() ? std::string{"?"} : r->job->host, r->job->port, r->job->error);
		log::printLine(log::script, "{}", msg);
		host->server()->sendToNC(msg);
	}
}

void socketDestroyed(gs2vm::Object* obj)
{
	if (auto* s = dynamic_cast<SocketObject*>(obj); s)
	{
		s->closeByScript();
		s->clients.clear();
	}
}

}
