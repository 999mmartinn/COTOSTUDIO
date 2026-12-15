#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace pocket
{
// Only queried on the message thread, after the input session has opened.
bool wiredOutput()
{
    auto outputs = [AVAudioSession sharedInstance].currentRoute.outputs;
    return outputs.count == 1 && [outputs.firstObject.portType isEqualToString:AVAudioSessionPortHeadphones];
}

// The standalone JUCE display may have measured a temporary UIWindow.
juce::Rectangle<int> safeBounds (juce::Component& content)
{
    if (auto* peer = content.getPeer())
    {
        UIView* view = (__bridge UIView*) peer->getNativeHandle();
        if (view.window != nil)
        {
            auto& window = peer->getComponent();
            const auto insets = view.safeAreaInsets;
            const auto scale = juce::Desktop::getInstance().getGlobalScaleFactor();
            auto points = [scale] (CGFloat n) { return (int) std::ceil (n / scale); };
            const juce::BorderSize<int> border (points (insets.top), points (insets.left),
                                                points (insets.bottom), points (insets.right));
            return content.getLocalArea (&window, border.subtractedFrom (window.getLocalBounds()))
                          .getIntersection (content.getLocalBounds());
        }
    }
    return content.getLocalBounds();
}
}
