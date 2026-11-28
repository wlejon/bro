#pragma once

#include "embed/embed.h"

namespace bro::canvas { class CanvasScene; }
namespace bro::dom { class Element; }

namespace bro::bronze_host {

bronze::embed::Value makeCanvas2DContextValue(bronze::embed::Value canvasVal, dom::Element* el = nullptr);
canvas::CanvasScene* liveCanvasSceneFor(dom::Element* el);
dom::Element* liveCanvasElementFor(dom::Element* el);

}  // namespace bro::bronze_host
