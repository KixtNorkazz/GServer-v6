#ifndef GS2DRAWINGPANEL_H
#define GS2DRAWINGPANEL_H


#include <scripting/gs2/vm/GS2VM.h>

namespace preagonal::gs2
{

class GS2ServerHost;

gs2vm::ObjectPtr makeDrawingPanel(GS2ServerHost* host, const std::vector<gs2vm::Value>& args);
void drawingPanelDestroyed(gs2vm::Object* obj);

}

#endif
