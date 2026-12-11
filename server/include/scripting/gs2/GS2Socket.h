#ifndef GS2SOCKET_H
#define GS2SOCKET_H


#include <scripting/gs2/vm/GS2VM.h>

namespace preagonal::gs2
{

class GS2ServerHost;

gs2vm::ObjectPtr makeSocket(GS2ServerHost* host, const std::vector<gs2vm::Value>& args);
void pollSockets(GS2ServerHost* host);
gs2vm::ObjectPtr makeHttpRequest(GS2ServerHost* host, const std::string& url, const std::string& who);
void pollRequests(GS2ServerHost* host);
void socketDestroyed(gs2vm::Object* obj);

}

#endif
