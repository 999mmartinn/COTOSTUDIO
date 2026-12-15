#include "View.h"
#if JUCE_LINUX || POCKET_SIMULATOR_TEST
 #include "Tests.h"
#endif

namespace pocket
{
class MainWindow final : public DocumentWindow
{
public:
    MainWindow() : DocumentWindow ("CotoStudio Pocket", ink, closeButton)
    {
        setUsingNativeTitleBar (true);
        studio = new Studio();
        setContentOwned (studio, false);
       #if JUCE_IOS
        setFullScreen (true);
       #else
        setIcon (ImageCache::getFromMemory (PocketArt::CotoStudio_jpg, PocketArt::CotoStudio_jpgSize));
        const auto bounds = Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
        centreWithSize (jmin (390, bounds.getWidth()), jmin (800, bounds.getHeight() - 32));
       #endif
        setVisible (true);
    }
    void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
    Studio* studio = nullptr;
};

class PocketApp final : public JUCEApplication
{
public:
    const String getApplicationName() override { return "CotoStudio Pocket"; }
    const String getApplicationVersion() override { return "0.1.0"; }
    void initialise (const String& args) override
    {
       #if JUCE_LINUX
        if (args.trim() == "--selftest")
        {
            Studio test;
            auto dir = File::getSpecialLocation (File::tempDirectory).getChildFile ("PocketTest-" + Uuid().toString());
            std::cout << dir.getFullPathName() << std::endl;
            bool ok = dir.createDirectory().wasOk() && test.test (dir);
            std::cout << (ok ? "PASS" : "FAIL") << std::endl;
            setApplicationReturnValue (ok ? 0 : 1);
            quit();
            return;
        }
       #else
        ignoreUnused (args);
        Desktop::getInstance().setOrientationsEnabled (Desktop::upright);
       #endif
        window = std::make_unique<MainWindow>();
       #if POCKET_SIMULATOR_TEST
        // Wait for UIKit to attach the peer and supply the real safe area.
        Timer::callAfterDelay (1000, [studio = Component::SafePointer<Studio> (window->studio)]
        {
            const auto dir = File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("PocketTest");
            if (dir.createDirectory().failed()) return;
            const bool ok = studio && studio->isShowing() && studio->getWidth() >= 320
                         && studio->getHeight() > studio->getWidth() && studio->test (dir);
            dir.getChildFile ("result.txt").replaceWithText (ok ? "PASS" : "FAIL");
        });
       #endif
    }
    void suspended() override { if (window) window->studio->suspend(); }
    void shutdown() override { window.reset(); }
private:
    std::unique_ptr<MainWindow> window;
};
}
START_JUCE_APPLICATION (pocket::PocketApp)
