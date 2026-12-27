#include <range/v3/all.hpp>
#include "MainWindow.h"
#include <AUI/Spine/ASpineView.h>
#include <AUI/Util/UIBuildingHelpers.h>
#include <AUI/View/ALabel.h>
#include <AUI/View/AButton.h>
#include <AUI/Platform/APlatform.h>
#include <AUI/View/ADrawableView.h>
#include <AUI/View/AProgressBar.h>
#include <AUI/View/AForEachUI.h>
#include <AUI/View/AGroupBox.h>
#include <AUI/View/ASlider.h>
#include <AUI/View/ARadioGroup.h>
#include <AUI/View/ACheckBox.h>
#include <AUI/View/APathChooserView.h>
#include <AUI/Platform/AMessageBox.h>

using namespace declarative;

template <typename T>
std::span<const T> asSpan(spine::Vector<T>& v) {
    return { v.buffer(), v.size() };
}

MainWindow::MainWindow() : AWindow("spine-aui", 650_dp, 600_dp) {
    // we use a y-down coordinate system.
    spine::Bone::setYDown(true);
    loadFile(":anim/spineboy.atlas");
}

void MainWindow::loadFile(const APath& path) {
    try {
        if (path.empty()) {
            return;
        }

        auto atlas = [&] {
            AUrl url = path.substr(0, path.rfind('.')) + ".atlas";
            // auto buffer = AByteBuffer::fromStream(":anim/spineboy.atlas"_url.open());
            auto buffer = AByteBuffer::fromStream(url.open());
            return _new<spine::Atlas>(buffer.data(), buffer.size(), path.parent().toStdString().c_str(), &ASpineView::TEXTURE_LOADER);
        }();
        auto binary = _new<spine::SkeletonBinary>(atlas.get());
        auto skeletonData = [&] {
            AUrl url = path.substr(0, path.rfind('.')) + ".skel";
            // auto buffer = AByteBuffer::fromStream(":anim/spineboy.skel"_url.open());
            auto buffer = AByteBuffer::fromStream(url.open());
            return aui::ptr::manage_shared(
                binary->readSkeletonData(reinterpret_cast<const unsigned char*>(buffer.data()), buffer.size()));
        }();
        if (!binary->getError().isEmpty()) {
            throw AException("SkeletonBinary failed: {}"_format(binary->getError().buffer()));
        }

        auto animationStateData = _new<spine::AnimationStateData>(skeletonData.get());
        auto animations = asSpan(animationStateData->getSkeletonData()->getAnimations());
        animationStateData->setDefaultMix(0.2f);

        auto spineView = _new<ASpineView>(atlas, skeletonData, animationStateData) AUI_OVERRIDE_STYLE { Expanding() } AUI_LET {
            // Set the skeleton's position to the center of
            // the screen and scale it to make it smaller.
            it->skeleton().setPosition(0, 0);
            it->skeleton().setScaleX(0.9);
            it->skeleton().setScaleY(0.9);

            // Create an AnimationState to drive animations on the skeleton. Set the "portal" animation
            // on track with index 0.
            if (auto animation = skeletonData->findAnimation("portal")) {
                it->animationState().setAnimation(0, animation, true);
            }
            if (auto animation = skeletonData->findAnimation("run")) {
                it->animationState().addAnimation(0, animation, true, 0);
            }
        };

        auto backgroundLayer = _new<AView>() AUI_OVERRIDE_STYLE { Expanding() };
        setContents(Stacked {
          backgroundLayer,
          spineView AUI_OVERRIDE_STYLE {
            FixedSize {
              AMetric(skeletonData->getWidth(), AMetric::T_DP),
              AMetric(skeletonData->getHeight(), AMetric::T_DP),
            },
            Border { 1_px, AColor::BLACK },
          },
          Label { "+" } AUI_OVERRIDE_STYLE { FontRendering::NEAREST },   // anchor point 0,0
          Horizontal::Expanding {
            Vertical {
              GroupBox {
                Label { "File" },
                _new<AFileChooserView>(
                    path,
                    AVector<ADesktop::FileExtension> {
                      { "Spine atlas", "atlas" },
                      { "Spine skel", "skel" },
                      { "All", "*" },
                    }) AUI_LET {
                        it->path() = path;
                        connect(it->path().changed, me::loadFile);
                    },
              },
              GroupBox {
                Label { "setAnimation" },
            AUI_DECLARATIVE_FOR(i, animations, AVerticalLayout) {
                    auto a = const_cast<spine::Animation*>(i);
                    // positionally, as the views example of AUI does: MSVC 14.29 fails with an internal compiler error
                    // on the designated initializers here
                    return Button {
                      Label { a->getName().buffer() },
                      [spineView, a] { spineView->animationState().setAnimation(0, a, true); },
                    };
                },
              },
              GroupBox {
                Label { "Mixing" },
                Vertical {
                  Slider {
                    0.2f,
                    [animationStateData](float v) { animationStateData->setDefaultMix(v); },
                  },
                  Horizontal {
                    Label { "0.0" },
                    SpacerExpanding(),
                    Label { "1.0" },
                  },
                },
              },
              CheckBox {
                false,
                [spineView](bool v) { spineView->setUsePma(v); },
                Label { "PMA rendering" },
              } AUI_OVERRIDE_STYLE { Padding(8_dp) },
              GroupBox {
                Label { "Background" },
                RadioGroup {
                  RadioButton { false, {}, Label { "white" } },
                  RadioButton { false, {}, Label { "black" } },
                  RadioButton { false, {}, Label { "art" } },
                  RadioButton { false, {}, Label { "colorful" } },
                } AUI_LET {
                        it->selectionId() = 0;
                        connect(it->selectionId(), [backgroundLayer](int i) {
                            switch (i) {
                                case 0:
                                    backgroundLayer->setCustomStyle({
                                      BackgroundSolid(AColor::WHITE),
                                      Expanding(),
                                    });
                                    break;
                                case 1:
                                    backgroundLayer->setCustomStyle({
                                      BackgroundSolid(AColor::BLACK),
                                      Expanding(),
                                    });
                                    break;
                                default:
                                    backgroundLayer->setCustomStyle({
                                      BackgroundImage(":bg/{}.jpg"_format(i - 1), {}, {}, Sizing::CONTAIN),
                                      Expanding(),
                                    });
                                    break;
                            }
                        });
                    } },
            } AUI_OVERRIDE_STYLE {
              MinSize { 150_dp },
              Backdrop { Backdrop::GaussianBlur { 30_dp } },
              BackgroundSolid { AColor::WHITE.transparentize(0.5f) },
            },
          },
        } AUI_OVERRIDE_STYLE { Padding(0) });
    } catch (const AException& e) {
        AMessageBox::show(nullptr, "Can't open file", e.getMessage());
    }
}
