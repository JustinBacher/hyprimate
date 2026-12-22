#pragma once
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "WindowAnimationFacts.hpp"
#include "WindowAnimationPort.hpp"
namespace hyprimate::animation {
    namespace detail {
        template <class T>
        inline char type_tag_storage;
        template <class T>
        inline const void *type_tag() noexcept {
            return &type_tag_storage<T>;
        }
        struct TypeOps {
            void (*copy_construct)(void *, const void *);
            void (*move_construct)(void *, void *) noexcept;
            void (*destroy)(void *) noexcept;
        };
        template <class T>
        struct TypeOpsHolder {
            static constexpr TypeOps VALUE{
                .copy_construct =
                    [](void *dst, const void *src) {
                        new (dst) T(*std::launder(reinterpret_cast<const T *>(src)));
                    },
                .move_construct =
                    [](void *dst, void *src) noexcept {
                        new (dst) T(std::move(*std::launder(reinterpret_cast<T *>(src))));
                    },
                .destroy =
                    [](void *obj) noexcept { std::launder(reinterpret_cast<T *>(obj))->~T(); },
            };
        };
        struct InlineStorage {
            alignas(std::max_align_t) std::byte data[64];
            const void *tag = nullptr;
            const TypeOps *ops = nullptr;
            InlineStorage() noexcept = default;
            template <class T>
            InlineStorage(T &&value) noexcept(std::is_nothrow_move_constructible_v<T>)
                requires(sizeof(T) <= 64 && alignof(T) <= alignof(std::max_align_t) &&
                         std::is_nothrow_move_constructible_v<std::remove_cvref_t<T>> &&
                         std::is_nothrow_destructible_v<std::remove_cvref_t<T>>)
            {
                using U = std::remove_cvref_t<T>;
                new (data) U(std::forward<T>(value));
                tag = type_tag<U>();
                ops = &TypeOpsHolder<U>::VALUE;
            }
            InlineStorage(const InlineStorage &other) {
                if (other.ops) {
                    tag = other.tag;
                    ops = other.ops;
                    ops->copy_construct(data, other.data);
                }
            }
            InlineStorage(InlineStorage &&other) noexcept {
                if (other.ops) {
                    tag = other.tag;
                    ops = other.ops;
                    ops->move_construct(data, other.data);
                    other.destroy();
                }
            }
            InlineStorage &operator=(const InlineStorage &other) {
                if (this != &other) {
                    InlineStorage copy(other);
                    *this = std::move(copy);
                }
                return *this;
            }
            InlineStorage &operator=(InlineStorage &&other) noexcept {
                if (this != &other) {
                    destroy();
                    if (other.ops) {
                        tag = other.tag;
                        ops = other.ops;
                        ops->move_construct(data, other.data);
                        other.destroy();
                    }
                }
                return *this;
            }
            ~InlineStorage() {
                destroy();
            }
            void destroy() noexcept {
                if (ops) {
                    ops->destroy(data);
                    ops = nullptr;
                    tag = nullptr;
                }
            }
            [[nodiscard]] explicit operator bool() const noexcept {
                return ops != nullptr;
            }
            template <class T>
            [[nodiscard]] const T *get_if() const noexcept {
                if (ops && tag == type_tag<T>()) {
                    return std::launder(reinterpret_cast<const T *>(data));
                }
                return nullptr;
            }
            template <class T>
            [[nodiscard]] T *get_if() noexcept {
                if (ops && tag == type_tag<T>()) {
                    return std::launder(reinterpret_cast<T *>(data));
                }
                return nullptr;
            }
        };
    }  // namespace detail
    template <class Tag>
    class TaggedValue {
        detail::InlineStorage m_storage;

      public:
        TaggedValue() noexcept = default;
        template <class T>
        static TaggedValue from(T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
            static_assert(sizeof(T) <= 64, "TaggedValue: stored type exceeds 64 bytes");
            static_assert(alignof(T) <= alignof(std::max_align_t),
                "TaggedValue: stored type alignment exceeds max_align_t");
            static_assert(std::is_nothrow_move_constructible_v<T>,
                "TaggedValue: stored type must be nothrow move constructible");
            static_assert(std::is_nothrow_destructible_v<T>,
                "TaggedValue: stored type must be nothrow destructible");
            TaggedValue result;
            result.m_storage = detail::InlineStorage(std::move(value));
            return result;
        }
        template <class T>
        [[nodiscard]] const T &get() const noexcept {
            const T *ptr = m_storage.get_if<T>();
            if (!ptr) {
                __builtin_trap();
            }
            return *ptr;
        }
        template <class T>
        [[nodiscard]] T &get() noexcept {
            T *ptr = m_storage.get_if<T>();
            if (!ptr) {
                __builtin_trap();
            }
            return *ptr;
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return static_cast<bool>(m_storage);
        }
        TaggedValue(const TaggedValue &) = default;
        TaggedValue(TaggedValue &&) noexcept = default;
        TaggedValue &operator=(const TaggedValue &) = default;
        TaggedValue &operator=(TaggedValue &&) noexcept = default;
        ~TaggedValue() = default;
    };
    struct NativeWindowRefTag {
        constexpr explicit NativeWindowRefTag() = default;
    };
    struct OwnedWindowImageTag {
        constexpr explicit OwnedWindowImageTag() = default;
    };
    using NativeWindowRef = TaggedValue<NativeWindowRefTag>;
    using OwnedWindowImage = TaggedValue<OwnedWindowImageTag>;
    class WindowImageView {
        const void *m_ptr = nullptr;
        const void *m_tag = nullptr;

      public:
        WindowImageView() noexcept = default;
        template <class T>
        static WindowImageView from(const T *ptr) noexcept {
            WindowImageView view;
            view.m_ptr = ptr;
            view.m_tag = detail::type_tag<T>();
            return view;
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return m_ptr != nullptr;
        }
        template <class T>
        [[nodiscard]] const T *try_get() const noexcept {
            if (m_ptr && m_tag == detail::type_tag<T>()) {
                return static_cast<const T *>(m_ptr);
            }
            return nullptr;
        }
        template <class T>
        [[nodiscard]] const T &get() const noexcept {
            const T *ptr = try_get<T>();
            if (!ptr) {
                __builtin_trap();
            }
            return *ptr;
        }
        WindowImageView(const WindowImageView &) noexcept = default;
        WindowImageView(WindowImageView &&) noexcept = default;
        WindowImageView &operator=(const WindowImageView &) noexcept = default;
        WindowImageView &operator=(WindowImageView &&) noexcept = default;
        ~WindowImageView() = default;
    };
    class WindowBackdropView {
        const void *m_ptr = nullptr;
        const void *m_tag = nullptr;

      public:
        WindowBackdropView() noexcept = default;
        template <class T>
        static WindowBackdropView from(const T *ptr) noexcept {
            WindowBackdropView view;
            view.m_ptr = ptr;
            view.m_tag = detail::type_tag<T>();
            return view;
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return m_ptr != nullptr;
        }
        template <class T>
        [[nodiscard]] const T *try_get() const noexcept {
            if (m_ptr && m_tag == detail::type_tag<T>()) {
                return static_cast<const T *>(m_ptr);
            }
            return nullptr;
        }
        template <class T>
        [[nodiscard]] const T &get() const noexcept {
            const T *ptr = try_get<T>();
            if (!ptr) {
                __builtin_trap();
            }
            return *ptr;
        }
        WindowBackdropView(const WindowBackdropView &) noexcept = default;
        WindowBackdropView(WindowBackdropView &&) noexcept = default;
        WindowBackdropView &operator=(const WindowBackdropView &) noexcept = default;
        WindowBackdropView &operator=(WindowBackdropView &&) noexcept = default;
        ~WindowBackdropView() = default;
    };
    class WindowCanvas {
        const void *m_canvas = nullptr;
        const void *m_tag = nullptr;
        PassKind (*m_pass_fn)(const void *) noexcept = nullptr;
        bool (*m_captures_pixels_fn)(const void *) noexcept = nullptr;
        bool (*m_workspace_switch_fn)(const void *) noexcept = nullptr;
        bool (*m_blur_mask_fn)(const void *) noexcept = nullptr;
        Vec2 (*m_image_size_fn)(const void *, const WindowImageView &) noexcept = nullptr;
        bool (*m_same_image_fn)(
            const void *, const WindowImageView &, const WindowImageView &) noexcept = nullptr;
        template <class C>
        static PassKind pass_delegate(const void *c) noexcept {
            return static_cast<const C *>(c)->pass();
        }
        template <class C>
        static bool captures_pixels_delegate(const void *c) noexcept {
            return static_cast<const C *>(c)->captures_pixels();
        }
        template <class C>
        static bool workspace_switch_delegate(const void *c) noexcept {
            return static_cast<const C *>(c)->workspace_switch();
        }
        template <class C>
        static bool blur_mask_delegate(const void *c) noexcept {
            if constexpr (requires { static_cast<const C *>(c)->blur_mask(); }) {
                return bool(static_cast<const C *>(c)->blur_mask());
            } else {
                return false;
            }
        }
        template <class C>
        static Vec2 image_size_delegate(const void *c, const WindowImageView &img) noexcept {
            return static_cast<const C *>(c)->image_size(img.get<typename C::Image>());
        }
        template <class C>
        static bool same_image_delegate(
            const void *, const WindowImageView &a, const WindowImageView &b) noexcept {
            return C::same_image(a.get<typename C::Image>(), b.get<typename C::Image>());
        }

      public:
        using Image = WindowImageView;
        using Backdrop = WindowBackdropView;
        WindowCanvas() noexcept = default;
        template <class C>
        explicit WindowCanvas(C &canvas) noexcept
            requires(!std::is_same_v<std::remove_cvref_t<C>, WindowCanvas>)
            : m_canvas(&canvas),
              m_tag(detail::type_tag<std::remove_cvref_t<C>>()),
              m_pass_fn(&pass_delegate<std::remove_cvref_t<C>>),
              m_captures_pixels_fn(&captures_pixels_delegate<std::remove_cvref_t<C>>),
              m_workspace_switch_fn(&workspace_switch_delegate<std::remove_cvref_t<C>>),
              m_blur_mask_fn(&blur_mask_delegate<std::remove_cvref_t<C>>),
              m_image_size_fn(&image_size_delegate<std::remove_cvref_t<C>>),
              m_same_image_fn(&same_image_delegate<std::remove_cvref_t<C>>) {
        }
        [[nodiscard]] PassKind pass() const noexcept {
            return m_pass_fn ? m_pass_fn(m_canvas) : PassKind::Inert;
        }
        [[nodiscard]] bool captures_pixels() const noexcept {
            return m_captures_pixels_fn ? m_captures_pixels_fn(m_canvas) : false;
        }
        [[nodiscard]] bool workspace_switch() const noexcept {
            return m_workspace_switch_fn ? m_workspace_switch_fn(m_canvas) : false;
        }
        [[nodiscard]] bool blur_mask() const noexcept {
            return m_blur_mask_fn ? m_blur_mask_fn(m_canvas) : false;
        }
        template <class C>
        [[nodiscard]] C &get() const noexcept {
            if (m_canvas && m_tag == detail::type_tag<std::remove_cvref_t<C>>()) {
                return *const_cast<C *>(static_cast<const C *>(m_canvas));
            }
            __builtin_trap();
        }
        [[nodiscard]] Vec2 image_size(const Image &image) const noexcept {
            return m_image_size_fn ? m_image_size_fn(m_canvas, image) : Vec2{};
        }
        [[nodiscard]] bool same_image(const Image &a, const Image &b) const noexcept {
            return m_same_image_fn ? m_same_image_fn(m_canvas, a, b) : false;
        }
        template <class C>
        static bool same_image(const typename C::Image &a, const typename C::Image &b) noexcept {
            return C::same_image(a, b);
        }
        template <class C>
        static Vec2 image_size(const typename C::Image &image) noexcept {
            return C::image_size(image);
        }
        WindowCanvas(const WindowCanvas &) noexcept = default;
        WindowCanvas(WindowCanvas &&) noexcept = default;
        WindowCanvas &operator=(const WindowCanvas &) noexcept = default;
        WindowCanvas &operator=(WindowCanvas &&) noexcept = default;
        ~WindowCanvas() = default;
    };
    template <class To, class From>
    constexpr Draw<To> rebind_window_draw(const Draw<From> &from,
        To *canvas,
        const typename To::Image *image,
        const typename To::Backdrop *backdrop) noexcept {
        Draw<To> to;
        to.canvas = canvas;
        to.image = image;
        to.backdrop = backdrop;
        to.source = from.source;
        to.output = from.output;
        to.canvas_box = from.canvas_box;
        to.image_origin = from.image_origin;
        to.image_size = from.image_size;
        to.scale = from.scale;
        to.window_rounding = from.window_rounding;
        to.window_rounding_power = from.window_rounding_power;
        to.alpha = from.alpha;
        to.real_pass = from.real_pass;
        to.monitor = from.monitor;
        to.window = from.window;
        to.frame = from.frame;
        to.includes_desktop_pixels = from.includes_desktop_pixels;
        to.close_bridge_serial = from.close_bridge_serial;
        to.worker_raster = from.worker_raster;
        to.worker_raster_serial = from.worker_raster_serial;
        to.output_transform = from.output_transform;
        to.queued_source = from.queued_source;
        to.mapped_blur_pair = from.mapped_blur_pair;
        return to;
    }
    template <class To, class From>
    constexpr ScreenDraw<To> rebind_screen_draw(const ScreenDraw<From> &from, To *canvas) noexcept {
        ScreenDraw<To> to;
        to.canvas = canvas;
        to.screen = from.screen;
        to.window = from.window;
        to.real_pass = from.real_pass;
        return to;
    }
    template <class C, class F>
    auto with_window_draw(const Draw<C> &draw, F &&f) {
        std::optional<WindowCanvas> canvas;
        if (draw.canvas) {
            canvas.emplace(*draw.canvas);
        }
        const WindowImageView image =
            draw.image ? WindowImageView::from(draw.image) : WindowImageView{};
        const WindowBackdropView backdrop =
            draw.backdrop ? WindowBackdropView::from(draw.backdrop) : WindowBackdropView{};
        const auto converted = rebind_window_draw<WindowCanvas>(draw,
            canvas ? &*canvas : nullptr,
            draw.image ? &image : nullptr,
            draw.backdrop ? &backdrop : nullptr);
        return std::forward<F>(f)(converted);
    }
    template <class C, class F>
    auto with_native_draw(const Draw<WindowCanvas> &draw, F &&f) {
        C *canvas = nullptr;
        if (draw.canvas) {
            canvas = &draw.canvas->template get<C>();
        }
        const typename C::Image *image = nullptr;
        if (draw.image) {
            image = draw.image->template try_get<typename C::Image>();
        }
        const typename C::Backdrop *backdrop = nullptr;
        if (draw.backdrop) {
            backdrop = draw.backdrop->template try_get<typename C::Backdrop>();
        }
        const auto converted = rebind_window_draw<C>(draw, canvas, image, backdrop);
        return std::forward<F>(f)(converted);
    }
    template <class C, class F>
    auto with_screen_draw(const ScreenDraw<C> &draw, F &&f) {
        std::optional<WindowCanvas> canvas;
        if (draw.canvas) {
            canvas.emplace(*draw.canvas);
        }
        const auto converted = rebind_screen_draw<WindowCanvas>(draw, canvas ? &*canvas : nullptr);
        return std::forward<F>(f)(converted);
    }
    template <class C, class F>
    auto with_native_screen_draw(const ScreenDraw<WindowCanvas> &draw, F &&f) {
        C *canvas = nullptr;
        if (draw.canvas) {
            canvas = &draw.canvas->template get<C>();
        }
        const auto converted = rebind_screen_draw<C>(draw, canvas);
        return std::forward<F>(f)(converted);
    }
}  // namespace hyprimate::animation
