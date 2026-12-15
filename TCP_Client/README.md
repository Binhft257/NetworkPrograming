# Client GTK3

## Chạy bằng VS Code trên Windows với Ubuntu WSL

Cài Ubuntu WSL 2 và extension **WSL** của Microsoft trong VS Code. Ubuntu WSL là môi trường riêng với Ubuntu trong VMware; thư viện phải được cài trong môi trường đang dùng.

Mở thư mục gốc project trong VS Code, nhấn **Ctrl+Shift+P** → **WSL: Reopen Folder in WSL** → chọn **Ubuntu**. Góc dưới trái cần hiện **WSL: Ubuntu**. Các terminal mới trong cửa sổ này chạy bằng Ubuntu.

Lần đầu trong Ubuntu WSL, cài công cụ build và thư viện:

```sh
sudo apt-get update
sudo apt-get install -y build-essential pkg-config libgtk-3-dev libsqlite3-dev libsodium-dev
```

Terminal thứ nhất, tại thư mục chứa `Makefile`:

```sh
make
./server 5500
```

Terminal thứ hai, cùng thư mục:

```sh
./client_gui
```

WSLg hiển thị cửa sổ GTK3 trên desktop Windows. Nếu dùng cùng thư mục project trên ổ Windows, source và `database/events.db` vẫn là các file đang có; đăng ký/tạo sự kiện khi test sẽ ghi vào database đó. Có thể sao lưu database trước khi nhập dữ liệu thử.

## Chạy trên Ubuntu trong VMware

Từ thư mục gốc project:

```sh
make
./server 5500
```

Mở terminal thứ hai, vào cùng thư mục:

```sh
./client_gui
```

GUI tự kết nối `127.0.0.1:5500`. Nếu server nằm ở máy khác, mở mục **Máy chủ**, nhập IPv4/cổng rồi bấm **Kết nối**. Có thể truyền ngay khi chạy: `./client_gui 192.168.1.10 5500`.

Lần build đầu, `make` cài các thư viện còn thiếu bằng `sudo apt-get`. Các lần sau không cần cài lại. Chỉ build GUI: `make client_gui`. Client dòng lệnh vẫn chạy bằng `./client 127.0.0.1 5500`.

Đăng ký xong cần đăng nhập. Khi tạo sự kiện, chọn ngày trên lịch và nhập giờ/phút; client tự định dạng thời gian theo UTC+07:00. Đăng xuất giữ kết nối TCP để có thể đăng nhập lại.

Khi bàn giao VMware, giữ source, file `database/events.db` và chương trình đã build trên ổ đĩa của máy ảo. GTK3 được cài trong máy ảo nên thầy không cần cài GTK3 trên Windows. Mở máy ảo Ubuntu có desktop để chạy GUI.

## Phần chung để Khanh làm tiếp

| File | Trách nhiệm |
| --- | --- |
| `gui.c` | Cửa sổ, tài khoản, trạng thái và tiếp nhận thông báo |
| `app.h` | Các widget dùng chung và kết nối của một cửa sổ |
| `network.c/.h` | Kết nối TCP, gửi JSON, ghép frame CRLF, tách RESPONSE/NOTIFICATION |
| `events.c/.h` | Tạo, danh sách, lọc và chi tiết sự kiện của Bình |

Luồng gửi: callback nút → tạo `cJSON data` → `app_send_request(app, "COMMAND", data)` → `cJSON_Delete(data)`. Hàm gửi đã sao chép dữ liệu trước khi trả về.

Luồng nhận: socket → `on_message()` trong `gui.c`. RESPONSE được chuyển tới hàm xử lý của màn hình; NOTIFICATION vào `handle_notification()`. JSON nhận chỉ được mượn trong callback, không lưu con trỏ để dùng sau.

Khanh có thể thêm `friends.c/.h` theo cách của `events.c/.h`:

1. Thêm trang vào `app->notebook` trong lúc tạo cửa sổ.
2. Gửi lệnh qua `app_send_request()` và xử lý RESPONSE trong `on_message()`.
3. Thêm xử lý từng loại push trong `handle_notification()`.
4. Xoá dữ liệu tài khoản của trang khi đăng xuất/mất kết nối; thêm file mới vào `GUI_SOURCES`/`GUI_HEADERS` trong Makefile.

Mỗi cửa sổ dùng một kết nối và chỉ chờ một request tại một thời điểm vì đặc tả chưa có requestId. NOTIFICATION vẫn nhận được trong lúc chờ response và không làm mất request đang chờ. Các callback chạy trong vòng lặp GTK; tránh gọi `recv()` chặn hoặc mở thêm socket cho từng màn hình. Nút thao tác được bật lại khi nhận response; nếu máy chủ không phản hồi, có thể bấm **Ngắt kết nối** rồi kết nối lại.

GUI không thay đổi giao thức hay mã server. Phần này chuẩn bị đường nhận push; các chức năng push cụ thể phía server do Khanh triển khai tiếp.
