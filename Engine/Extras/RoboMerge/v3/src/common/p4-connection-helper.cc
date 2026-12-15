// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// One long-lived Perforce connection for p4-connection-pool.ts, built on the P4 C++ API. For each request it gives the
// stdout, stderr and exit status the p4 CLI would, in one of three output modes:
//   j  `p4 -ztag -Mj`: one JSON object per record or message, keys sorted
//   z  `p4 -ztag`: "... key value" lines per record, messages to stderr
//   t  plain `p4`: info lines and text as printed, messages to stderr
// The API hands over records and messages as the server sent them; the text modes follow the default ClientUser
// (the P4 API's sample/clientuser.cc), which is what the CLI prints with.
//
// Request, one line: id, mode, prog, version, client, cwd, then the command and its arguments, separated by \x1f.
//   prog and version are -zprog and -zversion. An empty client or cwd means the default. Nothing in a request may
//   contain \0, \x1f, \r or \n.
// Reply, one line: {"id":1,"exit":0,"stdout":"...","stderr":"..."}, exit 1 as p4 would (a message of severity 3),
//   or {"id":1,"fallback":"reason"} when the output can't be passed on as is, so the caller runs the p4 CLI.
// First line out: {"ready":true}
//
// The connection is made on the first request, and again after it drops or its login fails. The pool retires
// helpers; this never ends one itself.

#include <clientapi.h>
#include <debug.h>
#include <p4libs.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>

static const size_t MAX_OUTPUT = 500 * 1024 * 1024; // the CLI path's maxBuffer

// Strict: no overlong forms, surrogates or code points past U+10FFFF
static bool validUtf8(const char *s, size_t n)
{
	for (size_t i = 0; i < n; )
	{
		unsigned char c = (unsigned char)s[i];
		if (c < 0x80)
		{
			++i;
			continue;
		}
		size_t len;
		unsigned char low = 0x80, high = 0xbf; // range of the second byte
		if (c >= 0xc2 && c <= 0xdf) len = 2;
		else if (c >= 0xe0 && c <= 0xef)
		{
			len = 3;
			if (c == 0xe0) low = 0xa0;
			if (c == 0xed) high = 0x9f;
		}
		else if (c >= 0xf0 && c <= 0xf4)
		{
			len = 4;
			if (c == 0xf0) low = 0x90;
			if (c == 0xf4) high = 0x8f;
		}
		else
			return false;
		if (i + len > n)
			return false;
		unsigned char second = (unsigned char)s[i + 1];
		if (second < low || second > high)
			return false;
		for (size_t j = 2; j < len; ++j)
			if (((unsigned char)s[i + j] >> 6) != 0x2)
				return false;
		i += len;
	}
	return true;
}

static void appendJsonString(std::string &out, const char *s, size_t n)
{
	static const char *hex = "0123456789abcdef";
	out += '"';
	for (size_t i = 0; i < n; ++i)
	{
		unsigned char c = (unsigned char)s[i];
		switch (c)
		{
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20)
			{
				out += "\\u00";
				out += hex[c >> 4];
				out += hex[c & 0xf];
			}
			else
				out += (char)c;
		}
	}
	out += '"';
}

// ClientUser::OutputInfo's prefix for a level
static const char *levelPrefix(int level)
{
	return level == 1 ? "... " : level == 2 ? "... ... " : "";
}

class Collector : public ClientUser
{
public:
	char mode = 'j';
	std::string out, err;
	bool failed = false;
	bool loginFailed = false; // the connection's login is no good: make a new one
	std::string unmappable;

	void Reset(char newMode)
	{
		mode = newMode;
		// swap rather than clear: this frees the last command's buffers, where clear keeps their capacity
		std::string().swap(out);
		std::string().swap(err);
		hadRaw = false;
		failed = false;
		loginFailed = false;
		unmappable.clear();
	}

	void OutputStat(StrDict *varList) override
	{
		// as the CLI: func and specFormatted are for the protocol, not output
		std::vector<std::pair<std::string, std::string>> fields;
		StrRef var, val;
		for (int i = 0; varList->GetVar(i, var, val); ++i)
		{
			if (var == "func" || var == P4Tag::v_specFormatted)
				continue;
			if (!validUtf8(var.Text(), var.Length()) || !validUtf8(val.Text(), val.Length()))
			{
				Unmappable("a field that isn't UTF-8");
				return;
			}
			fields.emplace_back(std::string(var.Text(), var.Length()), std::string(val.Text(), val.Length()));
		}
		if (mode == 'j')
		{
			std::map<std::string, std::string> sorted(fields.begin(), fields.end());
			std::string line = "{";
			for (const auto &field : sorted)
			{
				if (line.size() > 1)
					line += ',';
				appendJsonString(line, field.first.data(), field.first.size());
				line += ':';
				appendJsonString(line, field.second.data(), field.second.size());
			}
			AppendOut(line + "}\n");
			return;
		}
		// as ClientUser::OutputStat: other* fields a level deeper, then a blank line
		std::string text;
		for (const auto &field : fields)
			text += std::string(levelPrefix(field.first.compare(0, 5, "other") == 0 ? 2 : 1)) + field.first + " " + field.second + "\n";
		AppendOut(text + "\n");
	}

	void Message(Error *e) override
	{
		StrBuf text;
		if (e->IsInfo())
		{
			// as ClientUser::Message: an info message's generic is its level
			e->Fmt(text, EF_PLAIN);
			Info(e->GetGeneric(), text.Text());
			return;
		}
		int severity = e->GetSeverity();
		e->Fmt(text, EF_NEWLINE);
		if (severity >= E_FATAL)
		{
			Unmappable(std::string("a fatal error: ") + text.Text());
			return;
		}
		if (!validUtf8(text.Text(), text.Length()))
		{
			Unmappable("a message that isn't UTF-8");
			return;
		}
		// the CLI reads the ticket afresh for every command; a held connection may not
		for (const char *loginFailure : {"Your session has expired", "password (P4PASSWD) invalid or unset"})
		{
			if (strstr(text.Text(), loginFailure))
			{
				loginFailed = true;
				Unmappable(text.Text());
				return;
			}
		}
		failed = failed || severity >= E_FAILED;
		if (mode == 'j')
		{
			std::string line = "{\"data\":";
			appendJsonString(line, text.Text(), text.Length());
			AppendOut(line + ",\"generic\":" + std::to_string(e->GetGeneric()) + ",\"severity\":" + std::to_string(severity) + "}\n");
		}
		else
			AppendErr(text.Text());  // as ClientUser::HandleError and OutputError
	}

	void OutputInfo(char level, const char *data) override
	{
		Info(level - '0', data);
	}

	void OutputError(const char *data) override
	{
		if (mode == 'j')
			Unmappable("untagged error output");
		else if (!validUtf8(data, strlen(data)))
			Unmappable("error output that isn't UTF-8");
		else
			AppendErr(data);
	}

	void OutputText(const char *data, int length) override { Raw(data, length); }
	void OutputBinary(const char *data, int length) override { Raw(data, length); }

	void InputData(StrBuf *, Error *e) override
	{
		Unmappable("a command that reads stdin");
		e->Set(E_FAILED, "no input");
	}
	// the defaults print to stdout and read stdin, which carry the requests and replies
	void Prompt(Error *, StrBuf &, int, Error *e) override { NoPrompt(e); }
	void Prompt(Error *, StrBuf &, int, int, Error *e) override { NoPrompt(e); }
	void Prompt(const StrPtr &, StrBuf &, int, Error *e) override { NoPrompt(e); }
	void Prompt(const StrPtr &, StrBuf &, int, int, Error *e) override { NoPrompt(e); }
	void ErrorPause(char *, Error *e) override { NoPrompt(e); }
	// the defaults write to stdout or start programs that share it: no read the pool sends gets here
	void Edit(FileSys *, Error *e) override { Refuse("an editor", e); }
	void Diff(FileSys *, FileSys *, int, char *, Error *e) override { Refuse("diff output", e); }
	void Diff(FileSys *, FileSys *, FileSys *, int, char *, Error *e) override { Refuse("diff output", e); }
	void Merge(FileSys *, FileSys *, FileSys *, FileSys *, Error *e) override { Refuse("a merge", e); }
	void Help(const char *const *) override { Unmappable("help output"); }
	void HandleUrl(const StrPtr *) override { Unmappable("a URL to open"); }
	// pre-2002.1 servers report errors here rather than through Message
	void HandleError(Error *e) override { Message(e); }

	void Unmappable(const std::string &reason)
	{
		if (unmappable.empty())
			unmappable = reason;
	}

	// After the command: raw text output has to be UTF-8 to go in the JSON reply
	void CheckRaw()
	{
		if (hadRaw && !validUtf8(out.data(), out.size()))
			Unmappable("output that isn't UTF-8");
	}

private:
	bool hadRaw = false;

	void NoPrompt(Error *e)
	{
		Refuse("a prompt", e);
	}

	void Refuse(const char *what, Error *e)
	{
		Unmappable(what);
		e->Set(E_FAILED, "not in the p4 connection helper");
	}

	void Info(int level, const char *data)
	{
		size_t n = strlen(data);
		if (!validUtf8(data, n))
		{
			Unmappable("info output that isn't UTF-8");
			return;
		}
		if (mode == 'j')
		{
			// -Mj ends the data with one newline
			std::string text(data, n);
			if (text.empty() || text.back() != '\n')
				text += '\n';
			std::string line = "{\"data\":";
			appendJsonString(line, text.data(), text.size());
			AppendOut(line + ",\"level\":" + std::to_string(level) + "}\n");
		}
		else
			AppendOut(std::string(levelPrefix(level)) + std::string(data, n) + "\n");  // as ClientUser::OutputInfo
	}

	void Raw(const char *data, int length)
	{
		// checked as UTF-8 once it's all in (CheckRaw): a character can straddle two chunks
		if (mode == 'j')
			Unmappable("text output");
		else
		{
			hadRaw = true;
			AppendOut(std::string(data, length));
		}
	}

	void AppendOut(const std::string &text)
	{
		if (out.size() + err.size() + text.size() > MAX_OUTPUT)
			Unmappable("output over the CLI's 500 MB");
		else if (unmappable.empty())
			out += text;
	}

	void AppendErr(const std::string &text)
	{
		if (out.size() + err.size() + text.size() > MAX_OUTPUT)
			Unmappable("output over the CLI's 500 MB");
		else if (unmappable.empty())
			err += text;
	}
};

static std::vector<std::string> split(const std::string &line, char sep)
{
	std::vector<std::string> parts;
	size_t start = 0;
	for (;;)
	{
		size_t end = line.find(sep, start);
		parts.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
		if (end == std::string::npos)
			return parts;
		start = end + 1;
	}
}

static void reply(const std::string &line)
{
	fwrite(line.data(), 1, line.size(), stdout);
	fputc('\n', stdout);
	fflush(stdout);
}

static void replyFallback(const std::string &id, const std::string &reason)
{
	std::string line = "{\"id\":" + id + ",\"fallback\":";
	appendJsonString(line, reason.data(), reason.size());
	reply(line + "}");
}

static std::string errorText(Error &e)
{
	StrBuf text;
	e.Fmt(&text);
	return text.Text();
}

struct Options
{
	std::string port, user;
};

static bool isId(const std::string &id)
{
	return !id.empty() && id.find_first_not_of("0123456789") == std::string::npos;
}

// The request loop. Its ClientApi is gone before main shuts the libraries down.
static void serve(const Options &opts)
{
	ClientApi client;
	Collector ui;
	if (!opts.port.empty())
		client.SetPort(opts.port.c_str());
	if (!opts.user.empty())
		client.SetUser(opts.user.c_str());

	char cwdBuf[4096];
	const std::string defaultCwd = getcwd(cwdBuf, sizeof cwdBuf) ? cwdBuf : ".";
	std::string defaultClient;
	bool haveDefaultClient = false;
	bool connected = false;

	auto disconnect = [&]() {
		Error ignored;
		client.Final(&ignored);
		connected = false;
	};

	reply("{\"ready\":true}");

	std::string line;
	while (std::getline(std::cin, line))
	{
		if (line.empty())
			continue;
		std::vector<std::string> fields = split(line, '\x1f');
		const std::string &id = fields[0];
		const std::string mode = fields.size() > 1 ? fields[1] : "";
		if (fields.size() < 7 || !isId(id) || (mode != "j" && mode != "z" && mode != "t"))
		{
			// not the request itself: its version can name a user
			fprintf(stderr, "bad request (%zu fields)\n", fields.size());
			if (isId(id))
				replyFallback(id, "a request the helper couldn't read");
			continue;
		}
		const std::string &prog = fields[2];

		if (connected && client.Dropped())
			disconnect();
		if (!connected)
		{
			// what the CLI sends, so the server shapes its output the same; tagged output is asked for per command
			client.SetProtocol("api", "99999");
			client.SetProtocol("enableStreams", "");
			client.SetProtocol("enableGraph", "");
			client.SetProtocol("expandAndmaps", "");
			// clientapi.h says both before and after Init: setting it each time covers both
			client.SetProg(prog.c_str());
			Error connectError;
			client.Init(&connectError);
			if (connectError.Test())
			{
				disconnect();
				replyFallback(id, "couldn't connect: " + errorText(connectError));
				continue;
			}
			connected = true;
			if (!haveDefaultClient)
			{
				// only valid after Init: it can be the host name
				defaultClient = client.GetClient().Text();
				haveDefaultClient = true;
			}
		}

		client.SetProg(prog.c_str());
		client.SetVersion(fields[3].c_str());
		client.SetClient(fields[4].empty() ? defaultClient.c_str() : fields[4].c_str());
		client.SetCwd(fields[5].empty() ? defaultCwd.c_str() : fields[5].c_str());
		if (mode != "t")
			client.SetVar(P4Tag::v_tag);

		std::vector<char *> args;
		for (size_t i = 7; i < fields.size(); ++i)
			args.push_back(&fields[i][0]);
		client.SetArgv((int)args.size(), args.data());

		ui.Reset(mode[0]);
		client.Run(fields[6].c_str(), &ui);

		ui.CheckRaw();
		if (client.Dropped())
			ui.Unmappable("the connection dropped");
		if (ui.loginFailed)
			disconnect();
		if (!ui.unmappable.empty())
		{
			replyFallback(id, ui.unmappable);
			continue;
		}
		std::string out = "{\"id\":" + id + ",\"exit\":" + (ui.failed ? "1" : "0") + ",\"stdout\":";
		appendJsonString(out, ui.out.data(), ui.out.size());
		out += ",\"stderr\":";
		appendJsonString(out, ui.err.data(), ui.err.size());
		// the CLI path's maxBuffer applies to what Node receives
		if (out.size() + 2 > MAX_OUTPUT)
		{
			replyFallback(id, "output over the CLI's 500 MB");
			continue;
		}
		out += '}';
		reply(out);
	}

	if (connected)
		disconnect();
}

int main(int argc, char **argv)
{
	// a dropped connection should show as Dropped(), not kill the helper
	signal(SIGPIPE, SIG_IGN);

	Options opts;
	for (int i = 1; i + 1 < argc; i += 2)
	{
		std::string opt = argv[i];
		if (opt == "--port") opts.port = argv[i + 1];
		else if (opt == "--user") opts.user = argv[i + 1];
	}

	Error e;
	P4Libraries::Initialize(P4LIBRARIES_INIT_ALL, &e);
	if (e.Test())
	{
		fprintf(stderr, "P4 API didn't initialise: %s\n", errorText(e).c_str());
		return 1;
	}

	// A held connection can sit idle between commands. TCP keepalive probes keep middleboxes (e.g. a NAT's 350 s idle
	// timeout) from dropping it, and mark it dead if the server has gone, so the next command fails at once and runs
	// with the CLI instead of waiting minutes for retransmits to give up.
	for (const char *tunable : {"net.keepalive.disable=0", "net.keepalive.idle=60", "net.keepalive.interval=10", "net.keepalive.count=3"})
		p4tunable.Set(tunable);
	serve(opts);
	P4Libraries::Shutdown(P4LIBRARIES_INIT_ALL, &e);
	return 0;
}
