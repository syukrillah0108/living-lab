TEMPLATE = app
TARGET = monitoring_app
QT += core gui widgets sql charts
CONFIG += c++11
SOURCES += main.cpp
LIBS += -lmosquitto